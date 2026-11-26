//! The files the content stage makes of a mod's declarations ([`Content::outputs`]), byte for byte the C's
//! (`mod_content_outputs` and its writers in `host/mod_content.c`): the fake game and the vectors expect them so.

use std::f64::consts::PI;

use super::curve;
use super::declare::{
    TABLES, anim_file, anim_last, icon_file, model_texture_file, path_closed, path_files, path_knots, patrol_gait,
    place_file, ref_stem, skin_file, skin_format, texture_name_of,
};
use super::raw::Src;
use super::{Content, Decl, Kind, count, path_hash, path_point_hash, place_hash, str_field};
use crate::byml::{Document, Node};
use crate::json::Json;

/// What the outputs read of the player's game: the files their patches target, as this game has them, and a reader
/// of its files.
#[derive(Clone, Copy, Default)]
pub struct Game<'a> {
    /// The text archives ("Mals/USen.Product.110.sarc.zs"), in the order the texts patches are made.
    pub mals: &'a [&'a str],
    /// The actor tables' paths (`None`: the game has none, and no rows patch is made for it).
    pub actor_info: Option<&'a str>,
    /// See `actor_info`.
    pub game_actor_info: Option<&'a str>,
    /// See `actor_info`.
    pub pouch_actor_info: Option<&'a str>,
    /// The flag list ("GameData/GameDataList.Product.110.byml.zs"); `None`: no flags patch is made.
    pub game_data_list: Option<&'a str>,
    /// The pause menu's table ("UI/Pouch/PouchTable/PouchTable.game__ui__PouchTable.bgyml"); `None` none.
    pub pouch_table: Option<&'a str>,
    /// The player's game files, `None` when there is no game to read: a modelOf declared is then the outputs' error,
    /// and so are an item's slot and a patrol.
    pub files: Option<&'a dyn GameFiles>,
}

/// The player's game, as the outputs read it.
pub trait GameFiles {
    /// A game model by the name content.modelOf was given (an actor's: its ModelInfo component's ModelProjectName and
    /// FmdbName; a model's: `"<project>.<fmdb>"`, or `"<project>"` for `<project>.<project>`), read from the player's
    /// copy; or why not (no such actor or model, an actor with no model).
    fn model_of(&self, name: &str) -> Result<GameModel, String>;
    /// A game file, decompressed, by its RomFS path; `None` when the game has none.
    fn file(&self, path: &str) -> Option<Vec<u8>>;
    /// The schedule of one of the game's actors (its AISchedule component's file, found through its ActorParam's
    /// parents) as the player's copy has it; or why not (no such actor, an actor with no schedule).
    fn schedule_of(&self, actor: &str) -> Result<GameSchedule, String>;
}

/// A game actor's schedule: its file, and what of a schedule the file has (a patch sets what is there and adds what
/// is not).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GameSchedule {
    /// The file a patch targets: its RomFS path, or its path inside the actors' packs.
    pub file: String,
    /// It has a `ConditionalSchedule` (the schedules the story's flags turn on).
    pub conditional: bool,
    /// It has a `DefaultSchedule`.
    pub default: bool,
    /// Its `DefaultSchedule` has an `ActionSchedule`.
    pub actions: bool,
}

impl GameSchedule {
    /// The schedule file an actor has when it has one of its own name, with every part there: what a game with no
    /// file to read (the fake game) takes an actor's for.
    #[must_use]
    pub fn named(actor: &str) -> GameSchedule {
        GameSchedule {
            file: format!("Component/AIScheduleParam/{actor}.game__component__AIScheduleParam.bgyml"),
            conditional: true,
            default: true,
            actions: true,
        }
    }
}

/// A game model's names.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GameModel {
    /// Its ModelProjectName.
    pub project: String,
    /// Its FmdbName.
    pub fmdb: String,
}

/// One output file's content.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum OutputFile {
    /// Its bytes.
    Bytes(Vec<u8>),
    /// A file to copy or make: a path in the mod's folder, or a recipe the writer makes it by (`bntx:<format>:<png>`,
    /// `bwav:<loop>:<file>`, `zs:<file>`: host/modapi/content.c's).
    Copy {
        /// The path or recipe.
        from: String,
    },
}

/// One output: its path in the stage's folder and its content.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Output {
    /// The path ("patches/rows-ActorInfo.json").
    pub path: String,
    /// What it holds.
    pub file: OutputFile,
}

/// Why the outputs could not be made (nothing is made then).
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum OutputError {
    /// An item has a slot, and the game has no pause-menu table this reads.
    #[error("the slot of {item}: this game has no pause-menu table this reads ({table})")]
    NoPouchTable {
        /// The item's game name.
        item: String,
        /// The table's path (or "UI/Pouch/PouchTable" when the game names none).
        table: String,
    },
    /// No slot of the pause menu holds the actor an item's slot names.
    #[error("the slot of {item}: no slot of the pause menu holds {with}")]
    NoSlot {
        /// The item's game name.
        item: String,
        /// The actor its slot names.
        with: String,
    },
    /// A modelOf names nothing the game has.
    #[error("content.modelOf(\"{of}\"): {why}")]
    ModelOf {
        /// The name it was given.
        of: String,
        /// Why (the reader's, or "this build reads no game models").
        why: String,
    },
    /// A patrol names a placement or an actor the game does not have so.
    #[error("content.patrol of the placement {placement}: {why}")]
    Patrol {
        /// The placement's id.
        placement: String,
        /// Why (the map's file has no such placement, the placement is another actor's, the actor has no schedule).
        why: String,
    },
}

impl OutputError {
    /// A stable code for the kind of error, which never changes meaning.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            OutputError::NoPouchTable { .. } => "plan.no_pouch_table",
            OutputError::NoSlot { .. } => "plan.no_slot",
            OutputError::ModelOf { .. } => "plan.model_of",
            OutputError::Patrol { .. } => "plan.patrol",
        }
    }
}

// ---- text out

/// A file being written.
#[derive(Default)]
pub(super) struct Buf(pub(super) Vec<u8>);

impl Buf {
    pub(super) fn s(&mut self, s: &str) {
        self.0.extend_from_slice(s.as_bytes());
    }
    /// A JSON string, escaped as the C wrote them: `"` and `\` with a backslash, a line break `\n`, another control
    /// character `\u00XX`, every other byte as it is.
    pub(super) fn jstr(&mut self, s: &[u8]) {
        self.0.push(b'"');
        for &c in s {
            match c {
                b'"' | b'\\' => self.0.extend_from_slice(&[b'\\', c]),
                b'\n' => self.0.extend_from_slice(b"\\n"),
                c if c < 0x20 => self.s(&format!("\\u{c:04x}")),
                c => self.0.push(c),
            }
        }
        self.0.push(b'"');
    }
    fn js(&mut self, s: &str) {
        self.jstr(s.as_bytes());
    }
    /// The entries' separator: `"\n  "` before the first, `",\n  "` before the others.
    fn sep(&mut self, any: &mut usize, comma: &str) {
        self.s(if *any > 0 { comma } else { "" });
        *any += 1;
    }
}

/// A string as the C's JSON writer wrote it.
pub(super) fn json_str(s: &[u8]) -> String {
    let mut b = Buf::default();
    b.jstr(s);
    String::from_utf8_lossy(&b.0).into_owned()
}

/// A number as C's `%.9g` writes it: 9 significant digits, the shorter of the fixed and the exponent forms, trailing
/// zeros dropped.
fn fmt_g9(x: f64) -> String {
    if x == 0.0 {
        return if x.is_sign_negative() { "-0".to_owned() } else { "0".to_owned() };
    }
    let e = format!("{x:.8e}");
    let (mant, exp) = e.split_once('e').unwrap_or((&e, "0"));
    let exp: i32 = exp.parse().unwrap_or(0);
    let strip = |s: &str| -> String {
        if s.contains('.') { s.trim_end_matches('0').trim_end_matches('.').to_owned() } else { s.to_owned() }
    };
    if !(-4..9).contains(&exp) {
        format!("{}e{}{:02}", strip(mant), if exp < 0 { '-' } else { '+' }, exp.unsigned_abs())
    } else {
        strip(&format!("{:.*}", (8 - exp) as usize, x))
    }
}

/// A flag's op of the flags patch: its name, kind and the declaration's default, values and reset as written.
pub(super) fn flag_op(b: &mut Buf, src: Src<'_>, name: &str) {
    let d = src.json;
    b.s("{\"op\": \"add\", \"name\": ");
    b.js(name);
    b.s(", \"kind\": ");
    b.s(d.get("kind").map_or("null", |k| src.raw(k)));
    for more in ["default", "values", "reset"] {
        if let Some(v) = d.get(more) {
            b.s(&format!(", \"{more}\": "));
            b.s(src.raw(v));
        }
    }
    // ("saved": false is the session's: left out)
    if d.get("saved") == Some(&Json::Bool(true)) {
        b.s(", \"saved\": true");
    }
    b.s("}");
}

/// A language code's language: "USen" en, "CNzh" zh-Hans, "TWzh" zh-Hant, another as it is ("" past 23 bytes).
fn lang_of(code: &str) -> String {
    match code {
        "CNzh" => "zh-Hans".to_owned(),
        "TWzh" => "zh-Hant".to_owned(),
        _ if code.len() == 4 && code.is_char_boundary(2) => code[2..].to_owned(),
        _ if code.len() < 24 => code.to_owned(),
        _ => String::new(),
    }
}

/// The keys a localized text may have for an archive ("Mals/USen.Product.110.sarc.zs"), best first: its code, its
/// language, the manifest's defaultLanguage ("USen") and its language, English.
fn lang_keys(archive: &str, dflt: &str) -> [String; 5] {
    let l = super::declare::leaf(archive);
    let code = super::cut(&l[..l.find('.').unwrap_or(l.len())], 23).to_owned();
    let dflt = if dflt.len() < 24 { dflt.to_owned() } else { String::new() };
    let (code_lang, dflt_lang) = (lang_of(&code), lang_of(&dflt));
    [code, code_lang, dflt, dflt_lang, "en".to_owned()]
}

/// The text of a localized value for an archive, `None` when it has none (an object without any of its keys: its
/// first text).
fn text_for<'a>(v: Option<&'a Json>, archive: &str, dflt: &str) -> Option<&'a str> {
    let v = v?;
    if let Some(s) = v.as_str() {
        return Some(s);
    }
    let keys = lang_keys(archive, dflt);
    keys.iter().filter(|k| !k.is_empty()).find_map(|k| str_field(v, k)).or_else(|| v.as_object()?.first()?.1.as_str())
}

/// The outputs being made, and the game models the modelOfs name (read before any output is made).
struct Out<'c> {
    models: Vec<(&'c str, GameModel)>,
    files: Vec<Output>,
}

impl Out<'_> {
    fn emit(&mut self, path: impl Into<String>, b: Buf) {
        self.files.push(Output { path: path.into(), file: OutputFile::Bytes(b.0) });
    }
    fn copy(&mut self, path: impl Into<String>, from: impl Into<String>) {
        self.files.push(Output { path: path.into(), file: OutputFile::Copy { from: from.into() } });
    }
}

impl Content {
    /// The files made of the declarations, in the order the C made them, `plan.json` last (its presence says the
    /// outputs are whole); or why none can be made (an item's slot, a modelOf or a patrol the game lacks).
    pub fn outputs(&self, g: &Game<'_>) -> Result<Vec<Output>, OutputError> {
        // (the pause menu's slots, the modelOfs and the patrols, read from the player's game first: one the game
        // lacks makes nothing)
        let pouch = self.pouch_patch(g)?;
        let schedules = self.patrol_schedules(g)?;
        let mut models = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::ModelOf) {
            let m = match g.files {
                Some(f) => f.model_of(&e.name),
                None => Err("this build reads no game models".to_owned()),
            };
            let m = m.map_err(|why| OutputError::ModelOf { of: e.name.clone(), why })?;
            models.push((e.name.as_str(), m));
        }
        let mut o = Out { models, files: Vec::new() };
        for (path, table) in [g.actor_info, g.game_actor_info, g.pouch_actor_info].into_iter().zip(TABLES) {
            if let Some(path) = path {
                self.rows_patch(&mut o, path, table);
            }
        }
        self.texts_patches(&mut o, g);
        for (k, e) in self.decls.iter().filter(|e| e.kind == Kind::Patch).enumerate() {
            o.files.push(Output {
                path: format!("patches/patch-{k}.json"),
                file: OutputFile::Bytes(e.def.clone().into()),
            });
        }
        self.place_patches(&mut o);
        self.change_patches(&mut o);
        self.rails_patches(&mut o);
        self.walk_patches(&mut o);
        self.schedule_patches(&mut o, &schedules);
        self.flags_patch(&mut o, g);
        self.pack_specs(&mut o);
        self.tree_specs(&mut o);
        self.assets(&mut o);
        if let Some(p) = pouch {
            o.emit("patches/pouch.json", p);
        }
        let mut files = o.files;
        files.push(Output { path: "plan.json".to_owned(), file: OutputFile::Bytes(self.plan().into_bytes()) });
        Ok(files)
    }

    /// The game model a declaration's "model" names, if any: `(project, fmdb, a game model's)`.
    fn model_of_decl(&self, o: &Out<'_>, d: &Json) -> Option<(String, String, bool)> {
        let m = str_field(d, "model")?;
        Some(match o.models.iter().find(|(of, _)| *of == m) {
            Some((_, g)) => (g.project.clone(), g.fmdb.clone(), true),
            None => (m.to_owned(), m.to_owned(), false),
        })
    }

    /// The actor table's rows patch: each actor and item copying its row (and its overrides of it), each changed game
    /// actor's row's paths set.
    fn rows_patch(&self, o: &mut Out<'_>, target: &str, table: &str) {
        let mut b = Buf::default();
        let mut any = 0;
        b.s("{\"description\": \"the content stage: new actors' rows\", \"target\": ");
        b.js(target);
        b.s(", \"rows\": [");
        let actor_info = table == "ActorInfo";
        for e in &self.decls {
            let project = format!("{}_{}", self.word, e.id);
            let skin = e.json.get("skin").is_some();
            let model = self.model_of_decl(o, &e.json);
            if e.kind == Kind::ChangeActor {
                // (a changed game actor: its own row's paths set, its model's names first)
                let set = e.json.get("rows").and_then(|r| r.get(table));
                let model = model.filter(|_| actor_info);
                let skin = actor_info && skin;
                let project_name = match &model {
                    Some((p, _, _)) => Some(p.as_str()),
                    None if skin => Some(project.as_str()),
                    None => None,
                };
                let fixed = [("ModelProjectName", project_name), ("FmdbName", model.as_ref().map(|m| m.1.as_str()))];
                for (field, value) in fixed {
                    let Some(value) = value else { continue };
                    b.sep(&mut any, ",");
                    b.s("\n  {\"op\": \"set\", \"key\": ");
                    b.js(&e.name);
                    b.s(&format!(", \"path\": \"{field}\", \"value\": "));
                    b.js(value);
                    b.s("}");
                }
                for (k, v) in set.and_then(Json::as_object).unwrap_or_default() {
                    // (the model's names win)
                    if ((model.is_some() || skin) && k == "ModelProjectName") || (model.is_some() && k == "FmdbName") {
                        continue;
                    }
                    b.sep(&mut any, ",");
                    b.s("\n  {\"op\": \"set\", \"key\": ");
                    b.js(&e.name);
                    b.s(", \"path\": ");
                    b.js(k);
                    b.s(", \"value\": ");
                    b.s(e.raw(v));
                    b.s("}");
                }
                continue;
            }
            if !e.kind.is_actor() {
                continue;
            }
            let pouch = table == "PouchActorInfo";
            if pouch && e.kind != Kind::Item {
                continue;
            }
            let rows = e.json.get("rows");
            let set = match e.json.get("pouch") {
                Some(p) if pouch => Some(p),
                _ => rows.and_then(|r| r.get(table)),
            };
            b.sep(&mut any, ",");
            b.s("\n  {\"op\": \"add\", \"key\": ");
            b.js(&e.name);
            b.s(", \"from\": ");
            b.js(str_field(&e.json, "from").unwrap_or_default());
            if set.is_some() || ((model.is_some() || skin) && actor_info) {
                b.s(", \"set\": {");
                let mut n = 0;
                if let (Some((p, f, _)), true) = (&model, actor_info) {
                    // (the row says the model too: its project and file)
                    b.s("\"ModelProjectName\": ");
                    b.js(p);
                    b.s(", \"FmdbName\": ");
                    b.js(f);
                    n = 2;
                } else if skin && actor_info {
                    b.s("\"ModelProjectName\": ");
                    b.js(&project);
                    n = 1;
                }
                for (k, v) in set.and_then(Json::as_object).unwrap_or_default() {
                    if model.is_some() && actor_info && (k == "ModelProjectName" || k == "FmdbName") {
                        continue;
                    }
                    if skin && actor_info && k == "ModelProjectName" {
                        continue;
                    }
                    if n > 0 {
                        b.s(", ");
                    }
                    n += 1;
                    b.js(k);
                    b.s(": ");
                    b.s(e.raw(v));
                }
                b.s("}");
            }
            b.s("}");
        }
        b.s("\n]}\n");
        if any > 0 {
            o.emit(format!("patches/rows-{table}.json"), b);
        }
    }

    /// One texts patch for each archive and message file the texts name.
    fn texts_patches(&self, o: &mut Out<'_>, g: &Game<'_>) {
        const POUCH: &str = "ActorMsg/PouchContent.msbt";
        // (the message files the texts name, the items' first, each once)
        let mut files: Vec<&str> = Vec::new();
        for e in &self.decls {
            let f = match e.kind {
                Kind::Item => Some(POUCH),
                Kind::Text => str_field(&e.json, "file"),
                Kind::Messages => Some(e.name.as_str()),
                _ => None,
            };
            if let Some(f) = f
                && !files.contains(&f)
            {
                files.push(f);
            }
        }
        for archive in g.mals {
            for (fi, file) in files.iter().enumerate() {
                let mut b = Buf::default();
                let mut any = 0;
                b.s("{\"description\": \"the content stage: texts\", \"target\": ");
                b.js(archive);
                b.s(", \"file\": ");
                b.js(file);
                // (one of the mod's own message files: made in the archive)
                if self.decls.iter().any(|e| e.kind == Kind::Messages && e.name == *file) {
                    b.s(", \"create\": true");
                }
                b.s(", \"texts\": [");
                let mut op = |b: &mut Buf, label: &str, v: Option<&Json>| {
                    if let Some(t) = text_for(v, archive, &self.lang) {
                        b.sep(&mut any, ",");
                        b.s("\n  {\"op\": \"set\", \"label\": ");
                        b.js(label);
                        b.s(", \"text\": ");
                        b.js(t);
                        b.s("}");
                    }
                };
                for e in &self.decls {
                    if e.kind == Kind::Item && *file == POUCH {
                        let (name, desc) = (e.json.get("name"), e.json.get("description"));
                        let get = e.json.get("getMessage").or(name);
                        op(&mut b, &format!("{}_Name", e.name), name);
                        op(&mut b, &format!("{}_Caption", e.name), desc);
                        op(&mut b, &format!("{}_GetCaption", e.name), desc);
                        op(&mut b, &format!("{}_GetMessage", e.name), get);
                    } else if e.kind == Kind::Text && str_field(&e.json, "file") == Some(*file) {
                        op(&mut b, str_field(&e.json, "label").unwrap_or_default(), e.json.get("text"));
                    } else if e.kind == Kind::Messages && e.name == *file {
                        for (k, m) in e.json.get("labels").and_then(Json::as_object).unwrap_or_default() {
                            op(&mut b, k, Some(m));
                        }
                    }
                }
                b.s("\n]}\n");
                if any > 0 {
                    let code = &lang_keys(archive, "")[0];
                    o.emit(format!("patches/texts-{code}-{fi}.json"), b);
                }
            }
        }
    }

    /// The new placements: a patch of add ops for each map file they go into, in their order.
    fn place_patches(&self, o: &mut Out<'_>) {
        // (each map file the placements go into, once, in their order: a child's, then an adult's)
        let files_of = |e: &Decl| -> Vec<String> {
            let (age, layer) = (str_field(&e.json, "age"), str_field(&e.json, "layer"));
            let map = str_field(&e.json, "map").unwrap_or_default();
            let mut v = Vec::new();
            if age != Some("adult") {
                v.push(place_file(map, false, layer));
            }
            if age != Some("child") {
                v.push(place_file(map, true, layer));
            }
            v
        };
        let mut files: Vec<String> = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Place) {
            for f in files_of(e) {
                if !files.contains(&f) {
                    files.push(f);
                }
            }
        }
        for (fi, file) in files.iter().enumerate() {
            let mut b = Buf::default();
            let mut any = 0;
            b.s("{\"description\": \"the content stage: placements\", \"target\": ");
            b.js(file);
            b.s(", \"placements\": [");
            for e in self.decls.iter().filter(|e| e.kind == Kind::Place && files_of(e).contains(file)) {
                let t = numbers(e.json.get("position"), 1.0, 0.0);
                let r = numbers(e.json.get("rotation"), PI / 180.0, 0.0);
                let s = numbers(e.json.get("scale"), 1.0, 1.0);
                let srt = [s[0], s[1], s[2], r[0], r[1], r[2], t[0], t[1], t[2]];
                b.sep(&mut any, ",");
                b.s(&format!(
                    "\n  {{\"op\": \"add\", \"hash\": \"0x{:016x}\", \"value\": {{\"Gyaml\": ",
                    place_hash(&self.mod_id, file, &e.id)
                ));
                b.js(str_field(&e.json, "actor").unwrap_or_default());
                b.s(&format!(", \"SRTHash\": {}, \"Translate\": {}", srt_hash(&srt), triple(&t)));
                if e.json.get("rotation").is_some() {
                    b.s(&format!(", \"Rotate\": {}", triple(&r)));
                }
                if e.json.get("scale").is_some() {
                    b.s(&format!(", \"Scale\": {}", triple(&s)));
                }
                if let Some(p) = e.json.get("params").filter(|p| count(p) > 0) {
                    b.s(", \"Dynamic\": ");
                    b.s(e.raw(p));
                }
                b.s("}}");
            }
            b.s("\n]}\n");
            if any > 0 {
                o.emit(format!("patches/place-{fi}.json"), b);
            }
        }
    }

    /// The changes of the game's placements: a patch of set ops for each map file they change, in their order.
    fn change_patches(&self, o: &mut Out<'_>) {
        let mut files: Vec<&str> = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Change) {
            let f = str_field(&e.json, "file").unwrap_or_default();
            if !files.contains(&f) {
                files.push(f);
            }
        }
        for (fi, file) in files.iter().enumerate() {
            let mut b = Buf::default();
            let mut any = 0;
            b.s("{\"description\": \"the content stage: changed placements\", \"target\": ");
            b.js(file);
            b.s(", \"placements\": [");
            for e in self.decls.iter().filter(|e| e.kind == Kind::Change && str_field(&e.json, "file") == Some(*file)) {
                if let Some(actor) = e.json.get("actor") {
                    b.sep(&mut any, ",");
                    b.s(&format!("\n  {{\"op\": \"set\", \"hash\": \"{}\", \"path\": \"Gyaml\", \"value\": ", e.name));
                    b.s(e.raw(actor));
                    b.s("}");
                }
                for (k, v) in e.json.get("params").and_then(Json::as_object).unwrap_or_default() {
                    b.sep(&mut any, ",");
                    b.s(&format!(
                        "\n  {{\"op\": \"set\", \"hash\": \"{}\", \"path\": \"Dynamic/{k}\", \"value\": ",
                        e.name
                    ));
                    b.s(e.raw(v));
                    b.s("}");
                }
            }
            b.s("\n]}\n");
            if any > 0 {
                o.emit(format!("patches/change-{fi}.json"), b);
            }
        }
    }

    /// The path a patrol walks (declared before it).
    fn patrol_path(&self, patrol: &Decl) -> Option<&Decl> {
        let name = str_field(&patrol.json, "path")?;
        self.decls.iter().find(|e| e.kind == Kind::Path && e.name == name)
    }

    /// The map file a patrol's placement and its path's rail are in (the path is of one age).
    fn patrol_file(&self, patrol: &Decl) -> String {
        self.patrol_path(patrol).and_then(|p| path_files(&p.json).into_iter().next()).unwrap_or_default()
    }

    /// Each patrolling actor's schedule as the player's game has it, once an actor, with the gait it walks at; and
    /// each patrol's placement checked against the map's file where the game has it to read (the placement is
    /// there, and it is the actor's).
    fn patrol_schedules(&self, g: &Game<'_>) -> Result<Vec<(&str, &str, GameSchedule)>, OutputError> {
        let mut out: Vec<(&str, &str, GameSchedule)> = Vec::new();
        let mut maps: Vec<(String, Option<Document>)> = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Patrol) {
            let fail = |why: String| OutputError::Patrol { placement: e.name.clone(), why };
            let Some(files) = g.files else { return Err(fail("this build reads no game files".to_owned())) };
            let actor = str_field(&e.json, "actor").unwrap_or_default();
            let file = self.patrol_file(e);
            if !maps.iter().any(|(f, _)| *f == file) {
                let doc = files.file(&file).and_then(|b| Document::read(&b).ok());
                maps.push((file.clone(), doc));
            }
            let map = maps.iter().find(|(f, _)| *f == file).and_then(|(_, d)| d.as_ref());
            if let Some(actors) =
                map.and_then(|d| d.root.as_ref()).and_then(|r| r.get("Actors")).and_then(Node::as_array)
            {
                let hash = u64::from_str_radix(e.name.trim_start_matches("0x"), 16).unwrap_or(0);
                let placed = actors.iter().find(|a| match a.get("Hash") {
                    Some(&Node::UInt64(h)) => h == hash,
                    Some(&Node::Int64(h)) => h as u64 == hash,
                    _ => false,
                });
                let Some(placed) = placed else {
                    return Err(fail(format!("{file} has no placement of that id")));
                };
                let is = placed.get("Gyaml").and_then(Node::text).unwrap_or_default();
                if is != actor {
                    return Err(fail(format!("the placement is {is}, not {actor}")));
                }
            }
            if !out.iter().any(|(a, _, _)| *a == actor) {
                out.push((actor, patrol_gait(&e.json), files.schedule_of(actor).map_err(fail)?));
            }
        }
        Ok(out)
    }

    /// The new rails: a patch of add ops for each map file the paths go into, each path the game's Guide rail through
    /// its points ([`curve::rail`]).
    fn rails_patches(&self, o: &mut Out<'_>) {
        let mut files: Vec<String> = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Path) {
            for f in path_files(&e.json) {
                if !files.contains(&f) {
                    files.push(f);
                }
            }
        }
        for (fi, file) in files.iter().enumerate() {
            let mut b = Buf::default();
            let mut any = 0;
            b.s("{\"description\": \"the content stage: paths\", \"target\": ");
            b.js(file);
            b.s(", \"rails\": [");
            for e in self.decls.iter().filter(|e| e.kind == Kind::Path && path_files(&e.json).contains(file)) {
                let rail = path_hash(&self.mod_id, file, &e.id);
                let closed = path_closed(&e.json);
                let smooth = str_field(&e.json, "curve") != Some("straight");
                b.sep(&mut any, ",");
                b.s(&format!(
                    "\n  {{\"op\": \"add\", \"hash\": \"0x{rail:016x}\", \"value\": {{\"Gyaml\": \"Guide\", \"Name\": \
                     \"Guide\", \"IsClosed\": {closed}, \"Points\": ["
                ));
                for (i, p) in curve::rail(&path_knots(&e.json), closed, smooth).iter().enumerate() {
                    b.s(if i > 0 { "," } else { "" });
                    b.s(&format!(
                        "\n    {{\"Gyaml\": \"Guide\", \"Hash\": \"0x{:016x}\", \"Translate\": {}",
                        path_point_hash(rail, i),
                        triple(&p.at)
                    ));
                    for (key, c) in [("Control0", p.control0), ("Control1", p.control1)] {
                        if let Some(c) = c {
                            b.s(&format!(", \"{key}\": {}", triple(&c)));
                        }
                    }
                    for (key, d) in [("PrevDistance", p.prev), ("NextDistance", p.next)] {
                        if let Some(d) = d {
                            b.s(&format!(", \"{key}\": {}", fmt_g9(d)));
                        }
                    }
                    b.s("}");
                }
                b.s("]}}");
            }
            b.s("\n]}\n");
            if any > 0 {
                o.emit(format!("patches/rails-{fi}.json"), b);
            }
        }
    }

    /// The patrols' placements: a patch for each map file, each placement made to follow its path's rail (the patch
    /// applier writes its Rails reference and its MoveRadius from the rail as the file has it).
    fn walk_patches(&self, o: &mut Out<'_>) {
        let mut files: Vec<String> = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Patrol) {
            let f = self.patrol_file(e);
            if !files.contains(&f) {
                files.push(f);
            }
        }
        for (fi, file) in files.iter().enumerate() {
            let mut b = Buf::default();
            let mut any = 0;
            b.s("{\"description\": \"the content stage: patrols\", \"target\": ");
            b.js(file);
            b.s(", \"placements\": [");
            for e in self.decls.iter().filter(|e| e.kind == Kind::Patrol && self.patrol_file(e) == *file) {
                b.sep(&mut any, ",");
                b.s(&format!(
                    "\n  {{\"op\": \"set\", \"hash\": \"{}\", \"rail\": \"{}\"}}",
                    e.name,
                    str_field(&e.json, "path").unwrap_or_default()
                ));
            }
            b.s("\n]}\n");
            if any > 0 {
                o.emit(format!("patches/walk-{fi}.json"), b);
            }
        }
    }

    /// Each patrolling actor's schedule: a keys patch of its schedule file that leaves one action, the game's own
    /// walk along the rail its placement names (`Wander1`) at every hour (`Always`), in place of its actions and of
    /// the schedules the story's flags turn on. The names are written as the game's files have them: the 32-bit hash
    /// of each, a uint.
    fn schedule_patches(&self, o: &mut Out<'_>, schedules: &[(&str, &str, GameSchedule)]) {
        for (k, (actor, gait, s)) in schedules.iter().enumerate() {
            let run = if *gait == "run" { "\"MovingAS\": \"Run\", " } else { "" };
            let slot = format!(
                "{{\"Setting\": {{\"IsTurnToTargetFromVeryClose\": false, {run}\"WaitMovePostTalkTime\": 0}}}}"
            );
            let mut ops: Vec<String> = Vec::new();
            if s.conditional {
                ops.push("{\"op\": \"set\", \"path\": \"ConditionalSchedule\", \"value\": []}".to_owned());
            }
            ops.push(match (s.default, s.actions) {
                (false, _) => format!(
                    "{{\"op\": \"add\", \"path\": \"DefaultSchedule\", \"value\": {{\"ActionSchedule\": [{slot}]}}}}"
                ),
                (true, false) => {
                    format!("{{\"op\": \"add\", \"path\": \"DefaultSchedule/ActionSchedule\", \"value\": [{slot}]}}")
                }
                (true, true) => {
                    format!("{{\"op\": \"set\", \"path\": \"DefaultSchedule/ActionSchedule\", \"value\": [{slot}]}}")
                }
            });
            for (key, name) in [("ActionTimeDivision", SCHEDULE_ALWAYS), ("ActionType", SCHEDULE_WANDER)] {
                ops.push(format!(
                    "{{\"op\": \"add\", \"path\": \"DefaultSchedule/ActionSchedule/0/{key}\", \"value\": {}, \"type\": \
                     \"uint\"}}",
                    crate::patch::flag_hash(name.as_bytes())
                ));
            }
            let mut b = Buf::default();
            b.s(&format!("{{\"description\": \"the content stage: the patrol of {actor}\", \"target\": "));
            b.js(&s.file);
            b.s(", \"ops\": [");
            for (i, op) in ops.iter().enumerate() {
                b.s(if i > 0 { ",\n  " } else { "\n  " });
                b.s(op);
            }
            b.s("\n]}\n");
            o.emit(format!("patches/schedule-{k}.json"), b);
        }
    }

    /// The flag list's patch: each flag added.
    fn flags_patch(&self, o: &mut Out<'_>, g: &Game<'_>) {
        let Some(list) = g.game_data_list else { return };
        let mut b = Buf::default();
        let mut any = 0;
        b.s("{\"description\": \"the content stage: new flags\", \"target\": ");
        b.js(list);
        b.s(", \"flags\": [");
        for e in self.decls.iter().filter(|e| e.kind == Kind::Flag) {
            if str_field(&e.json, "kind") == Some("bool64") {
                // (a placement's done flag: a key for each map file it is placed in, as place_patches places it, a
                // child's and an adult's of age "both")
                let Some(pl) = self.decls.iter().find(|p| p.kind == Kind::Place && p.id == e.id) else { continue };
                let (age, layer) = (str_field(&pl.json, "age"), str_field(&pl.json, "layer"));
                let map = str_field(&pl.json, "map").unwrap_or_default();
                for adult in [false, true] {
                    if (adult && age == Some("child")) || (!adult && age == Some("adult")) {
                        continue;
                    }
                    let key = format!("0x{:016x}", place_hash(&self.mod_id, &place_file(map, adult, layer), &pl.id));
                    b.s(if any > 0 { ",\n  " } else { "\n  " });
                    any += 1;
                    flag_op(&mut b, e.src(), &key);
                }
                continue;
            }
            b.s(if any > 0 { ",\n  " } else { "\n  " });
            any += 1;
            flag_op(&mut b, e.src(), &e.name);
        }
        b.s("\n]}\n");
        if any > 0 {
            o.emit("patches/flags.json", b);
        }
    }

    /// A tree of the mod's whose name the value is (a component's value that names a tree: content.tree's result).
    fn tree_named(&self, v: &Json) -> Option<&Decl> {
        let s = v.as_str()?;
        self.decls.iter().find(|e| e.kind == Kind::Tree && e.name == s)
    }

    /// A component change's value: as written, a tree's name made the reference the game reads
    /// (`"Work/AI/Root/<name>.ain"`).
    fn put_value(&self, b: &mut Buf, e: &Decl, v: &Json) {
        match self.tree_named(v) {
            Some(t) => b.s(&format!("\"Work/AI/Root/{}.ain\"", t.name)),
            None => b.s(e.raw(v)),
        }
    }

    /// Each new or changed actor's pack spec (`packs/<name>.txt`) and its component patches.
    fn pack_specs(&self, o: &mut Out<'_>) {
        for e in self.decls.iter().filter(|e| e.kind.packed()) {
            // (a changed game actor: its name and from the same, the pack builder's sign to change it in place)
            let from = if e.kind == Kind::ChangeActor {
                e.name.as_str()
            } else {
                str_field(&e.json, "from").unwrap_or_default()
            };
            let mut spec = format!("longshot content pack 1\nname {}\nfrom {from}\n", e.name);
            let model = self.model_of_decl(o, &e.json);
            let skin = e.json.get("skin").and_then(Json::as_object);
            // (the ModelInfo component's changes, written with the model's names)
            let mut mi: Option<&Json> = None;
            let mut trees: Vec<&Decl> = Vec::new();
            for (l, list) in ["params", "components"].into_iter().enumerate() {
                for (key, m) in e.json.get(list).and_then(Json::as_object).unwrap_or_default() {
                    // (params name the reference with "Ref" added when it is left out; components as written, the
                    // pack builder trying it then with "Ref")
                    let r = if l == 0 && !key.ends_with("Ref") { format!("{key}Ref") } else { key.clone() };
                    if (model.is_some() || skin.is_some()) && ref_stem(key) == "ModelInfo" {
                        mi = Some(m);
                        continue;
                    }
                    spec.push_str(&format!("component {r} packs/{}/{r}.json\n", e.name));
                    let mut p = Buf::default();
                    p.s("{\"target\": \"component\", \"ops\": [");
                    let mut n = 0;
                    for (k, v) in m.as_object().unwrap_or_default() {
                        p.sep(&mut n, ",");
                        p.s("\n  {\"op\": \"set\", \"path\": ");
                        p.js(k);
                        p.s(", \"value\": ");
                        self.put_value(&mut p, e, v);
                        p.s("}");
                        if let Some(t) = self.tree_named(v)
                            && !trees.iter().any(|x| std::ptr::eq(*x, t))
                            && trees.len() < 64
                        {
                            trees.push(t);
                        }
                    }
                    p.s("\n]}\n");
                    if n > 0 {
                        o.emit(format!("packs/{}/{r}.json", e.name), p);
                    }
                }
            }
            for a in e.json.get("add").and_then(Json::as_array).unwrap_or_default() {
                let r = str_field(a, "ref").unwrap_or_default();
                match str_field(a, "file") {
                    Some(file) => spec.push_str(&format!("add-file {r} {file}\n")),
                    None => spec.push_str(&format!("add-from {r} {}\n", str_field(a, "from").unwrap_or_default())),
                }
            }
            for r in e.json.get("remove").and_then(Json::as_array).unwrap_or_default() {
                spec.push_str(&format!("remove {}\n", r.as_str().unwrap_or_default()));
            }
            // (each tree a component names, made into the pack: its changes, its member)
            for t in &trees {
                spec.push_str(&format!("tree {} trees/{}.json AI/{}.ainb\n", t.id, t.name, t.name));
            }
            if let Some((mp, mf, game)) = &model {
                // (the ModelInfo component: its model names, and the params' changes of it)
                let how = if *game { "game-model" } else { "model" };
                spec.push_str(&format!("component ModelInfoRef packs/{}/ModelInfoRef.json\n{how} {mp} {mf}\n", e.name));
                let mut p = Buf::default();
                p.s("{\"target\": \"component\", \"ops\": [\n  {\"op\": \"set\", \"path\": \"ModelProjectName\", \"value\": ");
                p.js(mp);
                p.s("},\n  {\"op\": \"set\", \"path\": \"FmdbName\", \"value\": ");
                p.js(mf);
                p.s("}");
                self.model_info_ops(&mut p, e, mi);
                o.emit(format!("packs/{}/ModelInfoRef.json", e.name), p);
            }
            if let Some(anims) = e.json.get("animations").and_then(Json::as_array) {
                // (the Animation component's AnimationResources: each file's project, the first ones in their order)
                spec.push_str(&format!("component AnimationRef packs/{}/AnimationRef.json\n", e.name));
                let mut p = Buf::default();
                p.s("{\"target\": \"component\", \"ops\": [");
                let mut first = 0;
                for (k, m) in anims.iter().enumerate() {
                    let path = if anim_last(m) {
                        "AnimationResources/-".to_owned()
                    } else {
                        first += 1;
                        format!("AnimationResources/{}", first - 1)
                    };
                    p.s(if k > 0 { "," } else { "" });
                    p.s(&format!(
                        "\n  {{\"op\": \"add\", \"path\": \"{path}\", \"value\": {{\"ModelProjectName\": \"{}_{}_A{k}\"}}}}",
                        self.word, e.id
                    ));
                    spec.push_str(&format!("anim Model/{}_{}_A{k}.anim.bfres.zs\n", self.word, e.id));
                }
                p.s("\n]}\n");
                o.emit(format!("packs/{}/AnimationRef.json", e.name), p);
            }
            if let Some(skin) = skin {
                // (the ModelInfo component's project, the params' changes of it, and each texture's image)
                let project = format!("{}_{}", self.word, e.id);
                spec.push_str(&format!(
                    "component ModelInfoRef packs/{}/ModelInfoRef.json\nskin-model {project}\n",
                    e.name
                ));
                for (k, (texture, m)) in skin.iter().enumerate() {
                    spec.push_str(&format!("skin {texture} {} skins/{}/{k}.png\n", skin_format(m), e.name));
                }
                let mut p = Buf::default();
                p.s("{\"target\": \"component\", \"ops\": [\n  {\"op\": \"set\", \"path\": \"ModelProjectName\", \"value\": ");
                p.js(&project);
                p.s("}");
                self.model_info_ops(&mut p, e, mi);
                o.emit(format!("packs/{}/ModelInfoRef.json", e.name), p);
            }
            o.emit(format!("packs/{}.txt", e.name), Buf(spec.into_bytes()));
        }
    }

    /// The params' changes of the ModelInfo component, after its model's names, and the patch's end.
    fn model_info_ops(&self, p: &mut Buf, e: &Decl, mi: Option<&Json>) {
        for (k, v) in mi.and_then(Json::as_object).unwrap_or_default() {
            p.s(",\n  {\"op\": \"set\", \"path\": ");
            p.js(k);
            p.s(", \"value\": ");
            self.put_value(p, e, v);
            p.s("}");
        }
        p.s("\n]}\n");
    }

    /// Each tree's changes (`trees/<name>.json`), for the packs of the actors that name it.
    fn tree_specs(&self, o: &mut Out<'_>) {
        for e in self.decls.iter().filter(|e| e.kind == Kind::Tree) {
            let mut b = Buf::default();
            b.s("{\"tree\": 1, \"name\": ");
            b.js(&e.name);
            b.s(", \"from\": ");
            b.js(str_field(&e.json, "from").unwrap_or_default());
            if let Some(add) = e.json.get("add").filter(|a| count(a) > 0) {
                b.s(", \"add\": ");
                b.s(e.raw(add));
            }
            b.s(", \"patch\": ");
            b.s(e.json.get("patch").map_or("[]", |p| e.raw(p)));
            b.s("}\n");
            o.emit(format!("trees/{}.json", e.name), b);
        }
    }

    /// The mod's own files the outputs copy (or make by a recipe).
    fn assets(&self, o: &mut Out<'_>) {
        for e in &self.decls {
            if e.kind.packed() {
                // (a skin's images, for the pack's step)
                for (k, (_, m)) in e.json.get("skin").and_then(Json::as_object).unwrap_or_default().iter().enumerate() {
                    o.copy(format!("skins/{}/{k}.png", e.name), skin_file(m).unwrap_or_default());
                }
                // (a plain .anim.bfres made a frame: "zs:<file>")
                for (k, m) in e.json.get("animations").and_then(Json::as_array).unwrap_or_default().iter().enumerate() {
                    let f = anim_file(m).unwrap_or_default();
                    let from = if f.ends_with(".zs") { f.to_owned() } else { format!("zs:{f}") };
                    o.copy(format!("romfs/Model/{}_{}_A{k}.anim.bfres.zs", self.word, e.id), from);
                }
            }
            match e.kind {
                Kind::Sound => {
                    // (the mod's sound made the game's stream: "bwav:<loop>:<file>")
                    o.copy(format!("romfs/Sound/Resource/Stream/{}.bwav", e.name), sound_from(e));
                }
                Kind::Item => {
                    if let Some(icon) = e.json.get("icon") {
                        // (the icon and its shadow, each a PNG made a BNTX named as its file)
                        let (main, shadow) = (icon_file(icon, false), icon_file(icon, true));
                        o.copy(
                            format!("romfs/UI/Tex/Icon/{}.bntx.zs", e.name),
                            format!("bntx:bc7-srgb:{}", main.unwrap_or_default()),
                        );
                        o.copy(
                            format!("romfs/UI/Tex/IconSh/{}_Sh.bntx.zs", e.name),
                            format!("bntx:bc7-srgb:{}", shadow.unwrap_or_default()),
                        );
                    }
                }
                Kind::Model => {
                    o.copy(
                        format!("romfs/Model/{0}.{0}.bfres.zs", e.name),
                        str_field(&e.json, "file").unwrap_or_default(),
                    );
                    for t in e.json.get("textures").and_then(Json::as_array).unwrap_or_default() {
                        // (a PNG made a BNTX: "bntx:<format>:<file>")
                        let f = model_texture_file(t).unwrap_or_default();
                        let name = super::cut(texture_name_of(f), 250);
                        let from = if f.ends_with(".png") { model_png_from(t, f) } else { f.to_owned() };
                        o.copy(format!("romfs/Tex/{name}.bntx.zs"), from);
                    }
                }
                _ => {}
            }
        }
    }

    /// The pause menu's slots: each item's "slot" as an add to the actors of the slot that has its "with" (the table's
    /// lists of dictionaries, each with an "Actor" list of alternatives, the first holding an ActorShort of that name),
    /// a copy of that alternative with the item's name for its ActorShort (its strings and switches). `None` when no
    /// item has a slot.
    fn pouch_patch(&self, g: &Game<'_>) -> Result<Option<Buf>, OutputError> {
        let mut out = Buf::default();
        let mut table: Option<Node> = None;
        let mut any = 0;
        for e in self.decls.iter().filter(|e| e.kind == Kind::Item) {
            let Some(slot) = e.json.get("slot") else { continue };
            let with = str_field(slot, "with").unwrap_or_default();
            if table.is_none() {
                let bytes = g.pouch_table.zip(g.files).and_then(|(t, f)| f.file(t));
                let root =
                    bytes.and_then(|b| Document::read(&b).ok()).and_then(|d| d.root).filter(|r| r.as_dict().is_some());
                let Some(root) = root else {
                    return Err(OutputError::NoPouchTable {
                        item: e.name.clone(),
                        table: g.pouch_table.unwrap_or("UI/Pouch/PouchTable").to_owned(),
                    });
                };
                table = Some(root);
                out.s("{\"description\": \"the content stage: pause-menu slots\", \"target\": ");
                out.js(g.pouch_table.unwrap_or_default());
                out.s(", \"ops\": [");
            }
            let root = table
                .as_ref()
                .and_then(Node::as_dict)
                .ok_or_else(|| OutputError::NoSlot { item: e.name.clone(), with: with.to_owned() })?;
            // (the table's lists in their keys' order, each slot, each alternative)
            let found = root.iter().find_map(|(list, arr)| {
                arr.as_array()?.iter().enumerate().find_map(|(s, sl)| {
                    let alts = sl.get("Actor")?.as_array()?;
                    alts.iter()
                        .find(|a| a.get("ActorShort").and_then(Node::as_bytes) == Some(with.as_bytes()))
                        .map(|a| (list, s, a))
                })
            });
            let Some((list, at, alt)) = found else {
                return Err(OutputError::NoSlot { item: e.name.clone(), with: with.to_owned() });
            };
            out.s(if any > 0 { ",\n  " } else { "\n  " });
            any += 1;
            out.s("{\"op\": \"add\", \"path\": \"");
            // (the list's key as a JSON pointer's part: ~0 a '~', ~1 a '/')
            for &ch in list {
                match ch {
                    b'~' => out.s("~0"),
                    b'/' => out.s("~1"),
                    c => out.0.push(c),
                }
            }
            out.s(&format!("/{at}/Actor/-\", \"value\": {{"));
            let mut f = 0;
            for (k, v) in alt.as_dict().map(|d| d.iter().collect::<Vec<_>>()).unwrap_or_default() {
                let name = k == b"ActorShort";
                if !name && !matches!(v, Node::String(_) | Node::Bool(_)) {
                    continue;
                }
                if f > 0 {
                    out.s(", ");
                }
                f += 1;
                out.jstr(k);
                out.s(": ");
                match v {
                    _ if name => out.js(&e.name),
                    Node::String(s) => out.jstr(s),
                    Node::Bool(b) => out.s(if *b { "true" } else { "false" }),
                    _ => {}
                }
            }
            out.s("}}");
        }
        if any == 0 {
            return Ok(None);
        }
        out.s("\n]}\n");
        Ok(Some(out))
    }
}

/// The schedule's time division that holds at every hour, as the game's schedules name it (its hash is what the
/// file has: 3710534274).
const SCHEDULE_ALWAYS: &str = "Always";
/// The schedule's action of walking the Guide rail the placement names (1644798398).
const SCHEDULE_WANDER: &str = "Wander1";

/// How a model's PNG texture is made (the output's recipe `bntx:<format>:<file>`): bc7 or rgba8, sRGB (colour, the
/// default) or unorm.
fn model_png_from(t: &Json, file: &str) -> String {
    let obj = t.as_object().is_some();
    let format = if obj { str_field(t, "format") } else { None }.unwrap_or("bc7");
    let space = if obj && t.get("srgb") == Some(&Json::Bool(false)) { "unorm" } else { "srgb" };
    format!("bntx:{format}-{space}:{file}")
}

/// A sound's recipe: `bwav:<loop>:<file>`, the loop "game" (as the stream it replaces), "none", or the sample (at
/// 48 kHz) it starts at.
fn sound_from(e: &Decl) -> String {
    let how = match (e.json.get("loop"), e.json.get("loopStart").and_then(Json::as_f64)) {
        (_, Some(start)) => format!("{}", (start * 48000.0 + 0.5) as i64),
        (Some(l), None) => (if l == &Json::Bool(true) { "0" } else { "none" }).to_owned(),
        (None, None) => "game".to_owned(),
    };
    format!("bwav:{how}:{}", str_field(&e.json, "file").unwrap_or_default())
}

/// The game's SRTHash of a placement is not known (docs/dev/reference/content.md): this is the FNV-1a 32 of its scale,
/// rotation and position as floats' bytes.
fn srt_hash(v: &[f64; 9]) -> u32 {
    v.iter()
        .flat_map(|x| (*x as f32).to_le_bytes())
        .fold(0x811c_9dc5u32, |h, b| (h ^ u32::from(b)).wrapping_mul(0x0100_0193))
}

/// Three numbers of a list (scaled), the missing ones `dflt`.
fn numbers(v: Option<&Json>, scale: f64, dflt: f64) -> [f64; 3] {
    let mut out = [dflt; 3];
    for (o, m) in out.iter_mut().zip(v.and_then(Json::as_array).unwrap_or_default()) {
        *o = m.as_f64().unwrap_or(0.0) * scale;
    }
    out
}

fn triple(v: &[f64; 3]) -> String {
    format!("[{}, {}, {}]", fmt_g9(v[0]), fmt_g9(v[1]), fmt_g9(v[2]))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn numbers_as_printf_writes_them() {
        assert_eq!(fmt_g9(1.0), "1");
        assert_eq!(fmt_g9(-2.5), "-2.5");
        assert_eq!(fmt_g9(0.1), "0.1");
        assert_eq!(fmt_g9(1.0 / 3.0), "0.333333333");
        assert_eq!(fmt_g9(123_456_789.0), "123456789");
        assert_eq!(fmt_g9(1_234_567_890.0), "1.23456789e+09");
        assert_eq!(fmt_g9(0.000_012_5), "1.25e-05");
        assert_eq!(fmt_g9(0.0001), "0.0001");
        assert_eq!(fmt_g9(-0.0), "-0");
        assert_eq!(fmt_g9(90.0 * PI / 180.0), "1.57079633");
    }

    #[test]
    fn strings_as_the_c_escaped_them() {
        assert_eq!(json_str(b"a\"b\\c\nd\te\x01"), "\"a\\\"b\\\\c\\nd\\u0009e\\u0001\"");
        assert_eq!(json_str("é".as_bytes()), "\"é\"");
    }

    #[test]
    fn language_keys() {
        assert_eq!(lang_keys("Mals/USen.Product.1.sarc.zs", "EUfr"), ["USen", "en", "EUfr", "fr", "en"]);
        assert_eq!(lang_keys("Mals/CNzh.Product.1.sarc.zs", ""), ["CNzh", "zh-Hans", "", "", "en"]);
        let v = crate::json::parse(br#"{"fr": "Bonjour", "en": "Hello"}"#).unwrap();
        assert_eq!(text_for(Some(&v), "Mals/USen.Product.1.sarc.zs", ""), Some("Hello"));
        assert_eq!(text_for(Some(&v), "Mals/EUfr.Product.1.sarc.zs", ""), Some("Bonjour"));
        assert_eq!(text_for(Some(&v), "Mals/JPja.Product.1.sarc.zs", ""), Some("Hello"));
        let only_de = crate::json::parse(br#"{"de": "Hallo"}"#).unwrap();
        assert_eq!(text_for(Some(&only_de), "Mals/USen.Product.1.sarc.zs", ""), Some("Hallo"), "its first");
    }

    #[test]
    fn a_placement_and_its_patch() {
        let mut c = Content::new("local/seven-rupee", "USen");
        let id = c.declare("place", br#"{"id": "Pot", "map": "Field", "actor": "Obj_Jar", "position": [1, 2, 3]}"#);
        let id = id.unwrap();
        let out = c.outputs(&Game::default()).unwrap();
        let place = out.iter().find(|o| o.path == "patches/place-0.json").unwrap();
        let OutputFile::Bytes(b) = &place.file else { panic!("a file") };
        let text = String::from_utf8(b.clone()).unwrap();
        assert!(text.contains(&format!("\"hash\": \"{id}\"")), "the child's file's hash is the declaration's: {text}");
        assert!(text.contains("\"Translate\": [1, 2, 3]"), "{text}");
        assert_eq!(out.last().unwrap().path, "plan.json");
    }

    /// A game of one map file with a villager placed in it, and the villager's schedule file.
    struct Village {
        map: Vec<u8>,
        schedule: GameSchedule,
    }

    const VILLAGE_MAP: &str = "Banc/Village/Village_Adult_Static.bcett.byml.zs";

    fn dict(fields: Vec<(&str, Node)>) -> Node {
        let mut d = crate::byml::Dict::new();
        for (k, v) in fields {
            d.insert(k.as_bytes(), v);
        }
        Node::Dict(d)
    }

    fn byml(root: Node) -> Document {
        Document { big_endian: false, version: 7, root: Some(root) }
    }

    fn village_map() -> Document {
        let at = Node::Array(vec![Node::Float(1.0), Node::Float(0.0), Node::Float(2.0)]);
        let villager = dict(vec![
            ("Gyaml", Node::string("Npc_Villager")),
            ("Hash", Node::UInt64(0x00a1_b2c3_d4e5_f607)),
            ("Translate", at),
        ]);
        byml(dict(vec![("Actors", Node::Array(vec![villager]))]))
    }

    fn village_schedule() -> Document {
        let slot = dict(vec![("ActionType", Node::UInt(4_013_411_249)), ("StartTime", Node::UInt(6))]);
        let story = dict(vec![("ConditionFlag", Node::string("Story_IsAfter"))]);
        byml(dict(vec![
            ("ConditionalSchedule", Node::Array(vec![story])),
            (
                "DefaultSchedule",
                dict(vec![
                    ("ActionSchedule", Node::Array(vec![slot.clone(), slot])),
                    ("EventEntry", Node::Array(vec![Node::string("its talk")])),
                ]),
            ),
        ]))
    }

    impl GameFiles for Village {
        fn model_of(&self, name: &str) -> Result<GameModel, String> {
            Err(format!("no model {name}"))
        }
        fn file(&self, path: &str) -> Option<Vec<u8>> {
            (path == VILLAGE_MAP).then(|| self.map.clone())
        }
        fn schedule_of(&self, actor: &str) -> Result<GameSchedule, String> {
            if actor == "Npc_Villager" {
                Ok(self.schedule.clone())
            } else {
                Err(format!("the game has no actor {actor}"))
            }
        }
    }

    fn village() -> Village {
        Village { map: village_map().write().unwrap(), schedule: GameSchedule::named("Npc_Villager") }
    }

    fn patrol_content(actor: &str, placement: &str, gait: &str) -> Content {
        let mut c = Content::new("a/b", "");
        let rail = c
            .declare(
                "path",
                br#"{"id": "Loop", "map": "Village", "age": "adult", "closed": true,
                    "points": [[0, 0, 0], {"at": [8, 0, 0], "corner": true}, [8, 2, 6], [0, 0, 6]]}"#,
            )
            .unwrap();
        let def = format!(r#"{{"path": "{rail}", "actor": "{actor}", "placement": "{placement}"{gait}}}"#);
        c.declare("patrol", def.as_bytes()).unwrap();
        c
    }

    fn output<'o>(out: &'o [Output], path: &str) -> &'o [u8] {
        match &out.iter().find(|o| o.path == path).unwrap_or_else(|| panic!("no {path}")).file {
            OutputFile::Bytes(b) => b,
            OutputFile::Copy { .. } => panic!("{path} is a copy"),
        }
    }

    fn applied(doc: &mut Document, text: &[u8]) {
        let p = crate::patch::Patch::parse(text).unwrap_or_else(|e| panic!("{e}: {}", String::from_utf8_lossy(text)));
        let a = crate::patch::apply(doc, &[crate::patch::PatchUse { patch: &p, layer: 1 }]);
        assert!(a.failures.is_empty(), "{:?} of {}", a.failures, String::from_utf8_lossy(text));
    }

    #[test]
    fn the_schedules_names_are_the_games_hashes() {
        assert_eq!(crate::patch::flag_hash(SCHEDULE_ALWAYS.as_bytes()), 3_710_534_274);
        assert_eq!(crate::patch::flag_hash(SCHEDULE_WANDER.as_bytes()), 1_644_798_398);
    }

    #[test]
    fn a_patrol_makes_the_rail_the_follower_and_the_schedule() {
        let c = patrol_content("Npc_Villager", "00a1b2c3d4e5f607", "");
        let game = village();
        let out = c.outputs(&Game { files: Some(&game), ..Game::default() }).unwrap();
        let file = "Banc/Village/Village_Adult_Static.bcett.byml.zs";
        let rail = path_hash("a/b", file, "Loop");

        // the rail and the placement, onto the map as the game has it, in their files' order
        let mut order = vec!["patches/walk-0.json", "patches/rails-0.json", "patches/place-0.json"];
        order.sort_unstable();
        assert_eq!(order.last(), Some(&"patches/walk-0.json"), "the follower's patch applies after the rail's");
        let mut map = village_map();
        applied(&mut map, output(&out, "patches/rails-0.json"));
        applied(&mut map, output(&out, "patches/walk-0.json"));
        let root = map.root.unwrap();
        let rails = root.get("Rails").unwrap().as_array().unwrap();
        assert_eq!(rails.len(), 1);
        let r = &rails[0];
        assert_eq!(r.get("Hash"), Some(&Node::UInt64(rail)));
        assert_eq!(r.get("Gyaml"), Some(&Node::string("Guide")));
        assert_eq!(r.get("Name"), Some(&Node::string("Guide")));
        assert_eq!(r.get("IsClosed"), Some(&Node::Bool(true)));
        let points = r.get("Points").unwrap().as_array().unwrap();
        assert_eq!(points.len(), 4);
        for (i, p) in points.iter().enumerate() {
            assert_eq!(p.get("Hash"), Some(&Node::UInt64(path_point_hash(rail, i))));
            assert_eq!(p.get("Gyaml"), Some(&Node::string("Guide")));
            for key in ["Translate", "NextDistance", "PrevDistance"] {
                let v = p.get(key).unwrap_or_else(|| panic!("point {i} has no {key}"));
                let floats = match v {
                    Node::Array(a) => a.iter().all(|x| matches!(x, Node::Float(_))),
                    other => matches!(other, Node::Float(_)),
                };
                assert!(floats, "point {i}'s {key} is the game's float: {v:?}");
            }
            // (the second is a corner, as the game's own corners are: no handles)
            assert_eq!(p.get("Control0").is_some(), i != 1, "point {i}");
            assert_eq!(p.get("Control1").is_some(), i != 1, "point {i}");
        }
        assert_eq!(points[1].get("PrevDistance"), points[0].get("NextDistance"), "one length a way, on both its ends");
        assert_eq!(points[0].get("PrevDistance"), points[3].get("NextDistance"), "the way that closes the circuit");
        let villager = &root.get("Actors").unwrap().as_array().unwrap()[0];
        let refs = villager.get("Rails").unwrap().as_array().unwrap();
        assert_eq!(refs.len(), 1);
        assert_eq!(refs[0].get("Dst"), Some(&Node::UInt64(rail)));
        let Some(&Node::Float(radius)) = villager.get("MoveRadius") else { panic!("a float MoveRadius") };
        // (placed at (1, 0, 2): the far corner (8, 2, 6) is 8.3 away, and the curve goes a little past it)
        assert!((8.3..9.5).contains(&radius), "{radius}");

        // the schedule: one action, the walk, at every hour; the talk kept
        let mut schedule = village_schedule();
        let patch = output(&out, "patches/schedule-0.json");
        assert!(String::from_utf8_lossy(patch).contains(&game.schedule.file));
        applied(&mut schedule, patch);
        let root = schedule.root.unwrap();
        assert_eq!(root.get("ConditionalSchedule").unwrap().len(), 0);
        let default = root.get("DefaultSchedule").unwrap();
        assert_eq!(default.get("EventEntry").unwrap().len(), 1);
        let actions = default.get("ActionSchedule").unwrap().as_array().unwrap();
        assert_eq!(actions.len(), 1);
        assert_eq!(actions[0].get("ActionType"), Some(&Node::UInt(1_644_798_398)));
        assert_eq!(actions[0].get("ActionTimeDivision"), Some(&Node::UInt(3_710_534_274)));
        let setting = actions[0].get("Setting").unwrap();
        assert_eq!(setting.get("WaitMovePostTalkTime"), Some(&Node::Int(0)));
        assert_eq!(setting.get("IsTurnToTargetFromVeryClose"), Some(&Node::Bool(false)));
        assert_eq!(setting.get("MovingAS"), None, "a walk is the game's own gait: nothing names it");
    }

    #[test]
    fn a_patrols_schedule_adds_what_the_file_lacks_and_runs() {
        let c = patrol_content("Npc_Villager", "00a1b2c3d4e5f607", r#", "gait": "run""#);
        let mut game = village();
        game.schedule = GameSchedule {
            file: "Component/AIScheduleParam/Shared.bgyml".to_owned(),
            conditional: false,
            default: true,
            actions: false,
        };
        let out = c.outputs(&Game { files: Some(&game), ..Game::default() }).unwrap();
        let mut schedule = byml(dict(vec![("DefaultSchedule", dict(vec![]))]));
        applied(&mut schedule, output(&out, "patches/schedule-0.json"));
        let root = schedule.root.unwrap();
        assert!(root.get("ConditionalSchedule").is_none());
        let actions = root.get("DefaultSchedule").unwrap().get("ActionSchedule").unwrap().as_array().unwrap();
        assert_eq!(actions[0].get("Setting").unwrap().get("MovingAS"), Some(&Node::string("Run")));
        assert_eq!(actions[0].get("ActionType"), Some(&Node::UInt(1_644_798_398)));
        game.schedule.default = false;
        let out = c.outputs(&Game { files: Some(&game), ..Game::default() }).unwrap();
        let mut schedule = byml(dict(vec![]));
        applied(&mut schedule, output(&out, "patches/schedule-0.json"));
        assert!(schedule.root.unwrap().get("DefaultSchedule").unwrap().get("ActionSchedule").is_some());
    }

    #[test]
    fn a_patrol_the_game_lacks_makes_nothing() {
        let game = village();
        let g = Game { files: Some(&game), ..Game::default() };
        let e = patrol_content("Npc_Villager", "00a1b2c3d4e5f608", "").outputs(&g).unwrap_err();
        assert_eq!(e.code(), "plan.patrol");
        assert_eq!(
            e.to_string(),
            "content.patrol of the placement 0x00a1b2c3d4e5f608: Banc/Village/Village_Adult_Static.bcett.byml.zs has \
             no placement of that id"
        );
        let e = patrol_content("Npc_Other", "00a1b2c3d4e5f607", "").outputs(&g).unwrap_err();
        assert!(e.to_string().ends_with("the placement is Npc_Villager, not Npc_Other"), "{e}");
        let e = patrol_content("Npc_Villager", "00a1b2c3d4e5f607", "").outputs(&Game::default()).unwrap_err();
        assert!(e.to_string().ends_with("this build reads no game files"), "{e}");
        // (a game whose map cannot be read, the fake game's: the placement is taken as given)
        let unread = Village { map: Vec::new(), schedule: GameSchedule::named("Npc_Villager") };
        assert!(
            patrol_content("Npc_Villager", "00a1b2c3d4e5f608", "")
                .outputs(&Game { files: Some(&unread), ..Game::default() })
                .is_ok()
        );
    }

    #[test]
    fn a_slot_without_a_table_makes_nothing() {
        let mut c = Content::new("a/b", "");
        c.declare("item", br#"{"id": "I", "from": "Item_A", "slot": {"with": "Item_B"}}"#).unwrap();
        let e = c.outputs(&Game::default()).unwrap_err();
        assert_eq!(e.code(), "plan.no_pouch_table");
        assert!(e.to_string().contains("UI/Pouch/PouchTable"), "{e}");
    }
}
