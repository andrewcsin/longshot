//! `content.map`, `content.entrance` and `content.exit`: maps of the mod's, places Link arrives at, and the ways there.
//!
//! **A map** is a row of the map table (`GameBancInfo`: the layout it loads), its parameters (`Banc/GameBancParam`: its
//! sky, its light, its rules), two layouts (`Banc/<map>/<map>_Static` and `_Dynamic`), its start positions
//! (`Banc/BancBasedResource/StartPos`), its baked light and its collision. A map of the mod's takes the parameters and the
//! baked light of one of the game's (`like`), and its layouts start empty: `place()` fills them.
//!
//! **An entrance** is what the game's own arrivals have: a start position of its map (looked up by the name the map change
//! gives), and an entrance actor of that name in the map, with an anchor Link walks to as he leaves and one his horse
//! stands at. The actor registers itself as it starts, and the game holds about five that are near each other: with more,
//! an arrival at one that came later never starts. So an entrance is there only while its own flag is set, which
//! `world.travelTo` sets as it asks for the map, and clears those of the map's other entrances.
//!
//! **An exit** is a box: Link in it is taken to an entrance, by the host (the game's own loading zones are bodies baked into
//! a map's collision, tied to their entrance actor).

use super::declare::{game_name_ok, map_files, map_name_ok, number_list};
use super::outputs::{Game, OutputError, OutputFile, json_str, numbers, srt_hash, triple};
use super::{Content, Decl, Kind, cut, place_hash, str_field};
use crate::byml::{Dict, Document, Node};
use crate::collision;
use crate::json::Json;

use std::f64::consts::PI;

type R<T = ()> = Result<T, String>;

macro_rules! bail {
    ($($t:tt)*) => { return Err(format!($($t)*)) };
}

/// The start positions' file.
const START_POS: &str = "Banc/BancBasedResource/StartPos.byml.zs";
/// The event that plays as Link arrives, when an entrance names none.
const ARRIVE: &str = "Dm_SY_BancChangeArrive";
/// What a map's parameters say of its own layout, terrain, grass and people, which a map of the mod's has none of.
const PARAMS_LEFT_OUT: [&str; 6] = [
    "FoliageScene",
    "HeightMapParam",
    "IsRaffleRichardAppearPos",
    "NpcIgnoreFootIKAreaInfoArray",
    "OptimizeChangeBancUnits",
    "UseNpcIgnoreFootIKArea",
];

// ---- the checks

/// A map (`{ id, like, collision, params, bake }`): its game name.
pub(super) fn map_ok(c: &Content, d: &Json) -> R<String> {
    for (k, _) in d.as_object().unwrap_or_default() {
        if !["id", "like", "collision", "params", "bake"].contains(&k.as_str()) {
            bail!("a map has \"{}\", which is not one of id, like, collision, params, bake", cut(k, 40));
        }
    }
    if !str_field(d, "like").is_some_and(game_name_ok) {
        bail!("a map's \"like\" is the game's map whose sky, light and rules it has (Market_Child)");
    }
    if let Some(of) = d.get("collision") {
        collision_ok(of)?;
    }
    if d.get("bake").is_some_and(|b| b.as_bool().is_none()) {
        bail!("a map's \"bake\" is true (the baked light of the map it is like, when left out) or false");
    }
    if d.get("params").is_some_and(|p| p.as_object().is_none_or(|m| m.len() > 64)) {
        bail!("a map's \"params\" is an object of at most 64 paths of its parameters and their values");
    }
    Ok(format!("{}_{}", c.word, str_field(d, "id").unwrap_or_default()))
}

/// A map's collision: a file the game reads, or a model and what its parts are.
fn collision_ok(of: &Json) -> R {
    let file_ok = super::declare::file_ok;
    let model = |f: &str| file_ok(f) && f.ends_with(".glb");
    if let Some(f) = of.as_str() {
        if !model(f) && !(file_ok(f) && (f.ends_with(".bphsc") || f.ends_with(".bphsc.zs"))) {
            bail!(
                "a map's \"collision\" is a model of the mod's (.glb), or a static compound body the game reads (.bphsc), \
                 or {{ model, ground, materials, water }}"
            );
        }
        return Ok(());
    }
    for (k, _) in of.as_object().unwrap_or_default() {
        if !["model", "ground", "materials", "water"].contains(&k.as_str()) {
            bail!("a map's collision has \"{}\", which is not one of model, ground, materials, water", cut(k, 40));
        }
    }
    if !str_field(of, "model").is_some_and(model) {
        bail!("a map's collision's \"model\" is a file of the mod's: a .glb model");
    }
    let grounds = || collision::GROUNDS.map(|(n, _)| n).join(", ");
    if of.get("ground").is_some_and(|g| !g.as_str().is_some_and(|g| collision::ground_of(g).is_some())) {
        bail!("a map's collision's \"ground\" is one of {}", grounds());
    }
    let materials = of.get("materials");
    if materials.is_some_and(|m| m.as_object().is_none_or(|m| m.len() > 256)) {
        bail!("a map's collision's \"materials\" is an object of the model's materials' names and their grounds");
    }
    for (k, g) in materials.and_then(Json::as_object).unwrap_or_default() {
        if !g.as_str().is_some_and(|g| g == collision::NO_GROUND || collision::ground_of(g).is_some()) {
            bail!("a map's collision's material \"{}\" is one of {}, or none", cut(k, 60), grounds());
        }
    }
    let water = of.get("water");
    if water.is_some_and(|w| w.as_array().is_none_or(|w| w.len() > collision::WATER)) {
        bail!("a map's collision's \"water\" is a list of at most {} boxes of water", collision::WATER);
    }
    for w in water.and_then(Json::as_array).unwrap_or_default() {
        for (k, _) in w.as_object().unwrap_or_default() {
            if !["top", "size", "face", "kind"].contains(&k.as_str()) {
                bail!("a box of water has \"{}\", which is not one of top, size, face, kind", cut(k, 40));
            }
        }
        let sides = w.get("size").and_then(Json::as_array).unwrap_or_default();
        let positive = sides.iter().all(|v| v.as_f64().is_some_and(|v| v > 0.0));
        if !number_list(w.get("top"), 3) || !number_list(w.get("size"), 3) || !positive {
            bail!(
                "a box of water has \"top\", the middle of its surface ([x, y, z]), and \"size\", its sides ([across, deep, \
                 across], each above 0)"
            );
        }
        if w.get("face").is_some_and(|f| !f.as_f64().is_some_and(|f| f.abs() <= 360.0)) {
            bail!("a box of water's \"face\" is the way it is turned, in degrees about y (-360 to 360)");
        }
        if w.get("kind").is_some_and(|k| !k.as_str().is_some_and(|k| collision::water_of(k).is_some())) {
            bail!("a box of water's \"kind\" is \"water\" (when left out), \"lava\" or \"bog\"");
        }
    }
    Ok(())
}

/// The recipe of a map's collision, or the file it is.
fn collision_from(e: &Decl, of: &Json) -> String {
    let file = of.as_str().or_else(|| str_field(of, "model")).unwrap_or_default();
    if !file.ends_with(".glb") {
        return if file.ends_with(".zs") { file.to_owned() } else { format!("zs:{file}") };
    }
    let mut spec = format!("{{\"map\": \"{}\"", e.name);
    for key in ["ground", "materials", "water"] {
        if let Some(v) = of.get(key) {
            spec.push_str(&format!(", \"{key}\": {}", e.raw(v)));
        }
    }
    spec.push('}');
    crate::assets::recipe::collision(&spec, file)
}

/// The maps a declaration is in, by the names the game has for them, a child's first: `<map>_Child` and `<map>_Adult`, or
/// the map of no age.
fn map_names(d: &Json) -> [Option<String>; 2] {
    let map = str_field(d, "map").unwrap_or_default();
    let age = str_field(d, "age");
    if age == Some("none") {
        let name = map.rsplit('/').next().unwrap_or(map).to_owned();
        return [Some(name.clone()), Some(name)];
    }
    let of = |suffix: &str, other: &str| (age != Some(other)).then(|| format!("{map}_{suffix}"));
    [of("Child", "adult"), of("Adult", "child")]
}

fn map_and_age_ok(d: &Json, what: &str) -> R {
    let age = str_field(d, "age");
    if d.get("age").is_some() && !matches!(age, Some("child" | "adult" | "both" | "none")) {
        bail!("{what}'s \"age\" is \"child\", \"adult\" or \"both\", or \"none\" (a map of no age)");
    }
    if !str_field(d, "map").is_some_and(|m| map_name_ok(m, age)) {
        bail!(
            "{what}'s \"map\" is a map's name (SomeVillage; with age \"none\" one of map()'s, SomeDungeon or Folder/SomeMap)"
        );
    }
    Ok(())
}

/// An entrance (`{ id, map, age, position, face, boot, always }`): the start position's name.
pub(super) fn entrance_ok(c: &Content, d: &Json) -> R<String> {
    for (k, _) in d.as_object().unwrap_or_default() {
        if !["id", "map", "age", "position", "face", "boot", "always"].contains(&k.as_str()) {
            bail!("an entrance has \"{}\", which is not one of id, map, age, position, face, boot, always", cut(k, 40));
        }
    }
    map_and_age_ok(d, "an entrance")?;
    if !number_list(d.get("position"), 3) {
        bail!("an entrance's \"position\" is [x, y, z]: where Link arrives");
    }
    if d.get("face").is_some_and(|f| !f.as_f64().is_some_and(|f| f.abs() <= 360.0)) {
        bail!("an entrance's \"face\" is the way Link faces as he arrives, in degrees about y (-360 to 360)");
    }
    if d.get("boot").is_some_and(|b| !b.as_str().is_some_and(game_name_ok)) {
        bail!("an entrance's \"boot\" is the event that plays as Link arrives ({ARRIVE} when left out)");
    }
    if d.get("always").is_some_and(|a| a.as_bool().is_none()) {
        bail!(
            "an entrance's \"always\" is true (there without world.travelTo: an exit of the game's leads to it) or false"
        );
    }
    let name = format!("{}_{}", c.word, str_field(d, "id").unwrap_or_default());
    Ok(name)
}

/// An exit (`{ id, map, age, center, size, face, to }`): its name, the mod's word and its id.
pub(super) fn exit_ok(c: &Content, d: &Json) -> R<String> {
    for (k, _) in d.as_object().unwrap_or_default() {
        if !["id", "map", "age", "center", "size", "face", "to"].contains(&k.as_str()) {
            bail!("an exit has \"{}\", which is not one of id, map, age, center, size, face, to", cut(k, 40));
        }
    }
    map_and_age_ok(d, "an exit")?;
    if !number_list(d.get("center"), 3) {
        bail!("an exit's \"center\" is [x, y, z]: the middle of its box");
    }
    let size = d.get("size");
    let positive =
        size.and_then(Json::as_array).unwrap_or_default().iter().all(|v| v.as_f64().is_some_and(|v| v > 0.0));
    if !number_list(size, 3) || !positive {
        bail!("an exit's \"size\" is [x, y, z]: its box's sides, each above 0");
    }
    if d.get("face").is_some_and(|f| !f.as_f64().is_some_and(|f| f.abs() <= 360.0)) {
        bail!("an exit's \"face\" is the way its box is turned, in degrees about y (-360 to 360)");
    }
    let to = str_field(d, "to").unwrap_or_default();
    if !to.contains(':') && !c.decls.iter().any(|e| e.kind == Kind::Entrance && e.name == to) {
        bail!("an exit's \"to\" is an entrance: entrance()'s result, or another mod's (\"owner/name:Id\")");
    }
    if to.len() > 200 {
        bail!("an exit's \"to\" is at most 200 bytes");
    }
    Ok(format!("{}_{}", c.word, str_field(d, "id").unwrap_or_default()))
}

// ---- what the host reads: the arrivals and the exits

/// Where a mod's entrance is, for a travel to it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Arrival {
    /// The maps it is in, by the game's names: the child's, the adult's.
    pub maps: [Option<String>; 2],
    /// Its start position.
    pub start: String,
    /// The event that plays as Link arrives.
    pub boot: String,
    /// The flag it is there by, if any.
    pub flag: Option<String>,
}

/// A mod's exit.
#[derive(Debug, Clone, PartialEq)]
pub struct Exit {
    /// The maps it is in, by the game's names.
    pub maps: [Option<String>; 2],
    /// Its box's middle.
    pub center: [f64; 3],
    /// Half its box's sides.
    pub half: [f64; 3],
    /// The way its box is turned, about y, in radians.
    pub turn: f64,
    /// The entrance it leads to: `":Id"` of this mod's, or `"owner/name:Id"`.
    pub to: String,
}

impl Exit {
    /// Whether a point is in its box.
    #[must_use]
    pub fn holds(&self, p: [f64; 3]) -> bool {
        let d: [f64; 3] = std::array::from_fn(|k| p[k] - self.center[k]);
        let (s, c) = self.turn.sin_cos();
        // (the point turned back by the box's turn)
        let local = [d[0] * c - d[2] * s, d[1], d[0] * s + d[2] * c];
        (0..3).all(|k| local[k].abs() <= self.half[k])
    }
}

/// The flag an entrance is there by.
fn flag_of(c: &Content, e: &Decl) -> Option<String> {
    (e.json.get("always") != Some(&Json::Bool(true))).then(|| format!("{}.Arrive{}", c.word, e.id))
}

fn arrival(c: &Content, e: &Decl) -> Arrival {
    Arrival {
        maps: map_names(&e.json),
        start: e.name.clone(),
        boot: str_field(&e.json, "boot").unwrap_or(ARRIVE).to_owned(),
        flag: flag_of(c, e),
    }
}

impl Content {
    /// The mod's entrance of an id.
    #[must_use]
    pub fn arrival(&self, id: &str) -> Option<Arrival> {
        self.decls.iter().find(|e| e.kind == Kind::Entrance && e.id == id).map(|e| arrival(self, e))
    }

    /// The mod's entrances, in their order.
    pub fn arrivals(&self) -> impl Iterator<Item = Arrival> + '_ {
        self.decls.iter().filter(|e| e.kind == Kind::Entrance).map(|e| arrival(self, e))
    }

    /// The mod's exits, in their order.
    pub fn exits(&self) -> impl Iterator<Item = Exit> + '_ {
        self.decls.iter().filter(|e| e.kind == Kind::Exit).map(|e| {
            let to = str_field(&e.json, "to").unwrap_or_default();
            let own = self.decls.iter().find(|x| x.kind == Kind::Entrance && x.name == to);
            Exit {
                maps: map_names(&e.json),
                center: numbers(e.json.get("center"), 1.0, 0.0),
                half: numbers(e.json.get("size"), 0.5, 0.0),
                turn: e.json.get("face").and_then(Json::as_f64).unwrap_or(0.0) * PI / 180.0,
                to: own.map_or_else(|| to.to_owned(), |x| format!(":{}", x.id)),
            }
        })
    }
}

/// The flags of the mod's entrances, as the ops of the flag list's patch.
pub(super) fn flag_ops(c: &Content) -> Vec<String> {
    let of = |e: &Decl| flag_of(c, e);
    let flags = c.decls.iter().filter(|e| e.kind == Kind::Entrance).filter_map(of);
    flags.map(|f| format!("{{\"op\": \"add\", \"name\": {}, \"kind\": \"bool\"}}", json_str(f.as_bytes()))).collect()
}

// ---- what is made

/// An op that adds a placement of the stage's own.
fn placed(hash: u64, actor: &str, name: &str, at: [f64; 3], turn: f64, more: &str) -> String {
    let rot = [0.0, turn, 0.0];
    let srt = [1.0, 1.0, 1.0, 0.0, turn, 0.0, at[0], at[1], at[2]];
    format!(
        "{{\"op\": \"add\", \"hash\": \"0x{hash:016x}\", \"value\": {{\"Gyaml\": \"{actor}\", \"Name\": \"{name}\", \
         \"SRTHash\": {}, \"Translate\": {}, \"Rotate\": {}{more}}}}}",
        srt_hash(&srt),
        triple(&at),
        triple(&rot)
    )
}

/// A file of the entrances' placements, and its ops.
type FileOps = Vec<(String, Vec<String>)>;

fn op_into(list: &mut FileOps, file: String, op: String) {
    match list.iter_mut().find(|(f, _)| *f == file) {
        Some((_, ops)) => ops.push(op),
        None => list.push((file, vec![op])),
    }
}

/// The entrances' placements: each map file's ops, and the start positions' ops.
fn entrances(c: &Content) -> (FileOps, Vec<String>) {
    let (mut files, mut starts): (FileOps, Vec<String>) = (Vec::new(), Vec::new());
    // (the maps of the mod's, whose rows are made here; the game's have theirs)
    let own: Vec<&str> = c.decls.iter().filter(|e| e.kind == Kind::Map).map(|e| e.name.as_str()).collect();
    let mut rows: Vec<(String, Vec<(String, String)>)> = own.iter().map(|m| ((*m).to_owned(), Vec::new())).collect();
    for e in c.decls.iter().filter(|e| e.kind == Kind::Entrance) {
        let (map, age) = (str_field(&e.json, "map").unwrap_or_default(), str_field(&e.json, "age"));
        let at = numbers(e.json.get("position"), 1.0, 0.0);
        let turn = e.json.get("face").and_then(Json::as_f64).unwrap_or(0.0) * PI / 180.0;
        // (the way he faces is into the map: the anchor he leaves by is behind him, the horse's before him)
        let ahead = |d: f64| [at[0] + turn.sin() * d, at[1], at[2] + turn.cos() * d];
        let presence = flag_of(c, e)
            .map(|f| {
                format!(", \"Presence\": {{\"FlagName\": \"{f}\", \"IsCheckLazy\": false, \"IsNegation\": false}}")
            })
            .unwrap_or_default();
        let names: Vec<String> = match age {
            Some("child") => map_names(&e.json)[0].iter().cloned().collect(),
            Some("adult") => map_names(&e.json)[1].iter().cloned().collect(),
            Some("none") => map_names(&e.json)[0].iter().cloned().collect(),
            _ => map_names(&e.json).into_iter().flatten().collect(),
        };
        for (file, name) in map_files(map, age, Some("static")).into_iter().zip(&names) {
            let hash = |part: &str| place_hash(&c.mod_id, &file, &format!("{}@{part}", e.id));
            let (go, horse) = (hash("go"), hash("horse"));
            let link = |to: u64| {
                format!(
                    "{{\"Dst\": \"0x{to:016x}\", \"Gyaml\": \"Reference\", \"Name\": \"Reference\", \"Src\": \
                     \"0x{:016x}\"}}",
                    hash("entrance")
                )
            };
            let more = format!(
                ", \"Dynamic\": {{\"FirstEventName\": \"Dm_SY_BancChangeGo\", \"NextBancParamNameAdult\": \"{name}\", \
                 \"NextBancParamNameChild\": \"{name}\", \"NextEventName\": \"{ARRIVE}\", \"NextStartPosName\": \
                 \"{start}\"}}, \"Links\": [{}, {}]{presence}",
                link(go),
                link(horse),
                start = e.name
            );
            let up = [at[0], at[1] + 1.0, at[2]];
            let ops = [
                placed(hash("entrance"), "FieldAndDungeonEntranceEventRequestActor", &e.name, up, turn, &more),
                placed(go, "DestinationAnchor", "FieldDungeonEntranceGo", ahead(-13.6), turn, &presence),
                placed(horse, "DestinationAnchor", "HorsePos", ahead(5.0), turn, &presence),
            ];
            for op in ops {
                op_into(&mut files, file.clone(), op);
            }
            let row = format!("{{\"Rot\": {}, \"Trans\": {}}}", floats([0.0, turn, 0.0]), floats(at));
            match rows.iter_mut().find(|(m, _)| m == name) {
                Some((_, list)) => list.push((e.name.clone(), row)),
                None => starts.push(format!("{{\"op\": \"add\", \"path\": \"{name}/{}\", \"value\": {row}}}", e.name)),
            }
        }
    }
    for (map, list) in rows {
        // (the map's default is its first entrance)
        let first = list.first().map_or_else(
            || format!("{{\"Rot\": {}, \"Trans\": {}}}", floats([0.0; 3]), floats([0.0; 3])),
            |(_, r)| r.clone(),
        );
        let mut all = vec![format!("\"\": {first}")];
        all.extend(list.iter().map(|(n, r)| format!("\"{n}\": {r}")));
        starts.push(format!("{{\"op\": \"add\", \"path\": \"{map}\", \"value\": {{{}}}}}", all.join(", ")));
    }
    (files, starts)
}

/// Three floats as a patch's JSON: a whole number is written with its point, or it would be an int.
fn floats(v: [f64; 3]) -> String {
    format!("[{:?}, {:?}, {:?}]", v[0], v[1], v[2])
}

/// The patches of the maps, the entrances and the start positions: each one's path and text.
pub(super) fn patches(c: &Content, g: &Game<'_>) -> Vec<(String, String)> {
    let mut out = Vec::new();
    let patch = |what: &str, target: &str, kind: &str, ops: &[String]| {
        format!(
            "{{\"description\": \"the content stage: {what}\", \"target\": {}, \"{kind}\": [\n  {}\n]}}\n",
            json_str(target.as_bytes()),
            ops.join(",\n  ")
        )
    };
    let (files, starts) = entrances(c);
    for (k, (file, ops)) in files.iter().enumerate() {
        out.push((format!("patches/entrance-{k}.json"), patch("entrances", file, "placements", ops)));
    }
    if !starts.is_empty() {
        out.push(("patches/starts.json".to_owned(), patch("start positions", START_POS, "ops", &starts)));
    }
    let rows: Vec<String> = c
        .decls
        .iter()
        .filter(|e| e.kind == Kind::Map)
        .map(|e| {
            format!(
                "{{\"op\": \"add\", \"key\": \"{0}\", \"from\": {1}, \"set\": {{\"BancMain\": \
                 \"Work/Banc/Scene/{0}/{0}.bcett.json\"}}}}",
                e.name,
                json_str(str_field(&e.json, "like").unwrap_or_default().as_bytes())
            )
        })
        .collect();
    if let Some(table) = g.banc_info.filter(|_| !rows.is_empty()) {
        out.push(("patches/rows-GameBancInfo.json".to_owned(), patch("maps", table, "rows", &rows)));
    }
    out
}

/// The files of the maps: each one's path in the stage's folder, and what it holds.
pub(super) fn files(c: &Content, g: &Game<'_>) -> Result<Vec<(String, OutputFile)>, OutputError> {
    let mut out: Vec<(String, OutputFile)> = Vec::new();
    for e in c.decls.iter().filter(|e| e.kind == Kind::Map) {
        let fail = |why: String| OutputError::Map { map: e.name.clone(), why };
        let like = str_field(&e.json, "like").unwrap_or_default();
        let (name, game) = (&e.name, g.files.filter(|f| f.reads_files()));
        let params = format!("Banc/GameBancParam/{like}.game__banc__GameBancParam.bgyml");
        let source = match game {
            Some(f) => {
                let bytes = f.file(&params).ok_or_else(|| fail(format!("the game has no map {like}")))?;
                Document::read(&bytes).map_err(|why| fail(format!("{params} cannot be read: {why}")))?
            }
            // (a stand-in without the game: the map's own parameters alone)
            None => Document { big_endian: false, version: 7, root: Some(Node::Dict(Dict::new())) },
        };
        let made = |root: Dict| {
            let doc = Document { big_endian: source.big_endian, version: source.version, root: Some(Node::Dict(root)) };
            doc.write().map(OutputFile::Bytes).map_err(|_| fail("its files are too large".to_owned()))
        };
        // its parameters
        let Some(Node::Dict(mut root)) = source.root.clone() else {
            return Err(fail(format!("{params} is no map's parameters")));
        };
        for key in PARAMS_LEFT_OUT {
            root.remove(key);
        }
        root.set("AreaIndex", Node::Int(0));
        let mut banc = Dict::new();
        banc.set("Main", Node::string(&format!("Work/Banc/Scene/{name}/{name}.bcett.json")));
        root.set("Banc", Node::Dict(banc));
        if let Some(scene) = super::plants::scene_param(c, name) {
            root.set("FoliageScene", Node::string(&scene));
        }
        let mut doc = Document { big_endian: source.big_endian, version: source.version, root: Some(Node::Dict(root)) };
        if let Some(set) = e.json.get("params").and_then(Json::as_object) {
            change(&mut doc, e, set).map_err(fail)?;
        }
        let bytes = doc.write().map_err(|_| fail("its parameters are too large".to_owned()))?;
        out.push((
            format!("romfs/Banc/GameBancParam/{name}.game__banc__GameBancParam.bgyml"),
            OutputFile::Bytes(bytes),
        ));
        // its layouts, empty
        for layer in ["Static", "Dynamic"] {
            let mut root = Dict::new();
            root.set("Actors", Node::Array(Vec::new()));
            if layer == "Static" {
                let mut header = Dict::new();
                header.set("PlacementGroups", Node::Array(Vec::new()));
                root.set("AiGroups", Node::Array(Vec::new()));
                root.set("PhiveHeader", Node::Dict(header));
            }
            out.push((format!("romfs/Banc/{name}/{name}_{layer}.bcett.byml.zs"), made(root)?));
        }
        // its collision: the mod's
        if let Some(of) = e.json.get("collision") {
            let from = collision_from(e, of);
            out.push((
                format!("romfs/Phive/StaticCompoundBody/{name}/{name}.Nin_Ounce_NVN2.bphsc.zs"),
                OutputFile::Copy { from },
            ));
        }
        // its baked light: the probes, the sky's and the scene's, under its name
        if let Some(f) = game.filter(|_| e.json.get("bake") != Some(&Json::Bool(false))) {
            let mut copy = |from: String, to: String| {
                out.push((format!("romfs/{to}"), OutputFile::Copy { from: format!("game:{from}") }));
            };
            let light = format!("Bake/Light/{like}.bklight.zs");
            if f.has(&light) {
                copy(light, format!("Bake/Light/{name}.bklight.zs"));
            }
            for file in f.list(&format!("Bake/Probe/Scene/{like}")) {
                copy(format!("Bake/Probe/Scene/{like}/{file}"), format!("Bake/Probe/Scene/{name}/{file}"));
            }
            for file in f.list("Bake/Scene") {
                if let Some(rest) = file.strip_prefix(&format!("{like}_G")).filter(|r| r.ends_with(".bkres.zs")) {
                    copy(format!("Bake/Scene/{file}"), format!("Bake/Scene/{name}_G{rest}"));
                }
            }
        }
    }
    Ok(out)
}

/// A map's parameters changed: each path set where they have it, else added.
fn change(doc: &mut Document, e: &Decl, set: &[(String, Json)]) -> Result<(), String> {
    for (path, v) in set {
        let text = |op: &str| {
            let path = json_str(path.as_bytes());
            format!(
                "{{\"target\": \"params\", \"ops\": [{{\"op\": \"{op}\", \"path\": {path}, \"value\": {}}}]}}",
                e.raw(v)
            )
        };
        let mut why = String::new();
        let done = ["set", "add"].iter().any(|op| match crate::patch::Patch::parse(text(op).as_bytes()) {
            Err(e) => {
                why = e.to_string();
                false
            }
            Ok(patch) => {
                let done = crate::patch::apply(doc, &[crate::patch::PatchUse { patch: &patch, layer: 0 }]);
                why = done.failures.into_iter().next().map(|f| f.why).unwrap_or_default();
                done.applied == 1
            }
        });
        if !done {
            return Err(format!("its params' \"{}\": {why}", cut(path, 80)));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_map_its_entrance_and_the_way_there() {
        let mut c = Content::new("a/b", "");
        let map = c.declare("map", br#"{"id": "Cave", "like": "Market_Child", "params": {"AreaIndex": 3}}"#).unwrap();
        let def = format!(r#"{{"id": "Mouth", "map": "{map}", "age": "none", "position": [1, 2, 3], "face": 90}}"#);
        let mouth = c.declare("entrance", def.as_bytes()).unwrap();
        let gate = c
            .declare(
                "entrance",
                br#"{"id": "Gate", "map": "Village", "age": "both", "position": [0, 0, 0], "always": true}"#,
            )
            .unwrap();
        let def = format!(
            r#"{{"id": "In", "map": "Village", "age": "child", "center": [5, 1, 5], "size": [4, 3, 1], "face": 90, "to": "{mouth}"}}"#
        );
        c.declare("exit", def.as_bytes()).unwrap();
        let g = Game { banc_info: Some("RSDB/GameBancInfo.byml.zs"), ..Game::default() };
        let patches = patches(&c, &g);
        let of = |path: &str| patches.iter().find(|(p, _)| p == path).map(|(_, t)| t.as_str()).unwrap();
        for (_, text) in &patches {
            crate::patch::Patch::parse(text.as_bytes()).unwrap_or_else(|e| panic!("{e}: {text}"));
        }
        let rows = of("patches/rows-GameBancInfo.json");
        assert!(rows.contains(&format!("\"key\": \"{map}\", \"from\": \"Market_Child\"")), "{rows}");
        let cave = of("patches/entrance-0.json");
        assert!(cave.contains(&format!("Banc/{map}/{map}_Static.bcett.byml.zs")), "{cave}");
        assert!(cave.contains(&format!("\"FlagName\": \"{}.ArriveMouth\"", c.word)), "{cave}");
        assert_eq!(cave.matches("\"op\": \"add\"").count(), 3, "{cave}");
        let child = of("patches/entrance-1.json");
        assert!(child.contains("Village_Child_Static") && !child.contains("Presence"), "{child}");
        assert!(of("patches/entrance-2.json").contains("Village_Adult_Static"));
        let starts = of("patches/starts.json");
        assert!(starts.contains(&format!("\"path\": \"Village_Child/{gate}\"")), "{starts}");
        assert!(starts.contains(&format!("\"path\": \"{map}\", \"value\": {{\"\": {{\"Rot\": [0.0, ")), "{starts}");
        assert_eq!(
            flag_ops(&c),
            [format!("{{\"op\": \"add\", \"name\": \"{}.ArriveMouth\", \"kind\": \"bool\"}}", c.word)]
        );
        let a = c.arrival("Mouth").unwrap();
        assert_eq!(a.maps, [Some(map.clone()), Some(map.clone())]);
        assert_eq!((a.start.as_str(), a.boot.as_str()), (mouth.as_str(), ARRIVE));
        assert_eq!(c.arrival("Gate").unwrap().flag, None);
        assert_eq!(c.arrivals().count(), 2);
        let exit = c.exits().next().unwrap();
        assert_eq!((exit.to.as_str(), exit.maps), (":Mouth", [Some("Village_Child".to_owned()), None]));
    }

    #[test]
    fn a_box_holds_what_is_in_it_as_it_is_turned() {
        let e = Exit {
            maps: [None, None],
            center: [10.0, 0.0, 0.0],
            half: [4.0, 1.0, 0.5],
            turn: PI / 2.0,
            to: String::new(),
        };
        assert!(e.holds([10.0, 0.5, 3.5]), "along its long side, which is z turned a quarter");
        assert!(!e.holds([13.0, 0.5, 0.0]));
        assert!(!e.holds([10.0, 1.5, 0.0]));
    }

    #[test]
    fn a_map_is_its_parameters_and_empty_layouts() {
        let mut c = Content::new("a/b", "");
        let map = c
            .declare("map", br#"{"id": "Cave", "like": "Market_Child", "collision": "maps/cave.bphsc", "params": {"AreaIndex": 3}}"#)
            .unwrap();
        let made = files(&c, &Game::default()).unwrap();
        let paths: Vec<&str> = made.iter().map(|(p, _)| p.as_str()).collect();
        assert_eq!(
            paths,
            [
                format!("romfs/Banc/GameBancParam/{map}.game__banc__GameBancParam.bgyml"),
                format!("romfs/Banc/{map}/{map}_Static.bcett.byml.zs"),
                format!("romfs/Banc/{map}/{map}_Dynamic.bcett.byml.zs"),
                format!("romfs/Phive/StaticCompoundBody/{map}/{map}.Nin_Ounce_NVN2.bphsc.zs"),
            ]
        );
        let OutputFile::Bytes(b) = &made[0].1 else { panic!() };
        let root = Document::read(b).unwrap().root.unwrap();
        assert_eq!(root.get("AreaIndex"), Some(&Node::Int(3)), "the map's own change last");
        let main = root.get("Banc").and_then(|b| b.get("Main")).and_then(Node::text).map(str::to_owned);
        assert_eq!(main, Some(format!("Work/Banc/Scene/{map}/{map}.bcett.json")));
        assert_eq!(made[3].1, OutputFile::Copy { from: "zs:maps/cave.bphsc".to_owned() });
        // of a model
        let def = br#"{"id": "Hall", "like": "Market_Child", "collision": {"model": "hall.glb", "materials": {"F": "wood"}}}"#;
        let hall = c.declare("map", def).unwrap();
        let made = files(&c, &Game::default()).unwrap();
        let OutputFile::Copy { from } = &made.last().unwrap().1 else { panic!() };
        let spec = format!(r#"{{"map": "{hall}", "materials": {{"F": "wood"}}}}"#);
        assert_eq!(*from, crate::assets::recipe::collision(&spec, "hall.glb"));
    }

    #[test]
    fn what_maps_refuse() {
        let mut c = Content::new("a/b", "");
        let cases = [
            ("map", r#"{"id": "A", "like": "a map"}"#, "\"like\" is the game's map"),
            ("map", r#"{"id": "A", "like": "M", "collision": "a.bin"}"#, "a static compound body"),
            ("map", r#"{"id": "A", "like": "M", "collision": {"model": "a.obj"}}"#, "a .glb model"),
            (
                "map",
                r#"{"id": "A", "like": "M", "collision": {"model": "a.glb", "ground": "cheese"}}"#,
                "one of stone, dirt",
            ),
            (
                "map",
                r#"{"id": "A", "like": "M", "collision": {"model": "a.glb", "materials": {"F": "cheese"}}}"#,
                "material \"F\" is one of",
            ),
            (
                "map",
                r#"{"id": "A", "like": "M", "collision": {"model": "a.glb", "water": [{"top": [0, 0, 0]}]}}"#,
                "\"top\", the middle of its surface",
            ),
            ("entrance", r#"{"id": "A", "map": "M"}"#, "\"position\" is [x, y, z]"),
            ("entrance", r#"{"id": "A", "map": "F/M", "position": [0, 0, 0]}"#, "\"map\" is a map's name"),
            ("exit", r#"{"id": "A", "map": "M", "center": [0, 0, 0], "size": [1, 0, 1], "to": ":B"}"#, "each above 0"),
            (
                "exit",
                r#"{"id": "A", "map": "M", "center": [0, 0, 0], "size": [1, 1, 1], "to": "B"}"#,
                "\"to\" is an entrance",
            ),
        ];
        for (kind, def, why) in cases {
            let said = c.declare(kind, def.as_bytes()).unwrap_err().to_string();
            assert!(said.contains(why), "{def}: {said}");
        }
    }
}
