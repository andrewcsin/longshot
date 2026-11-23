//! The schema read from small schemas written here: what loads, what is refused and why, the hash, and pieces of
//! each output; and the repository's own schema, which must load.

use std::path::{Path, PathBuf};

use schema::{Schema, SchemaError, sha256};

const API: &str = r#"[api]
version = "0.1"
namespaces = ["longshot", "game"]

[[module]]
name = "longshot"
doc = "The API itself."

[[module]]
name = "longshot/game"
doc = "The game as a whole. Its state, its flags."

[[context]]
name = "mod"
doc = "The mod's own interpreter."

[[context]]
name = "worker"
doc = "A worker."

[[context]]
name = "content"
doc = "The content module."

[[thread]]
name = "main"
doc = "The game's main thread."

[[phase]]
name = "acquire"
thread = "main"
doc = "Once a frame."

[[error]]
name = "LongshotError"
base = true
doc = "What every error extends."

[[error]]
name = "ArgumentError"
doc = "A wrong argument."

[[error]]
name = "ContextError"
doc = "The wrong place."

[[error]]
name = "PermissionError"
doc = "A permission missing."
fields = [{ name = "permission", type = "string", doc = "The permission." }]

[[error]]
name = "NotAvailableError"
doc = "A feature missing."
fields = [{ name = "feature", type = "string", doc = "The feature." }]

[[error]]
name = "UnknownNameError"
doc = "A name not in a list."
fields = [
  { name = "list", type = "string", doc = "Which list." },
  { name = "value", type = "string", doc = "The name." },
]

[[error]]
name = "ClaimError"
doc = "Claimed."

[[error]]
name = "StaleHandleError"
doc = "Released."

[[error]]
name = "LimitError"
doc = "A limit."

[[error]]
name = "HostError"
doc = "A bug in Longshot."

[[permission]]
name = "state.read"
risk = "low"
told = "Read the game's state."
since = "0.1"

[value]
depth = 64
bytes = 262144
doc = "JSON's data."
"#;

const TYPES: &str = r#"[[unit]]
name = "Seconds"
since = "0.1"
of = "number"
doc = "Seconds."

[[enum]]
name = "GameMode"
since = "0.1"
doc = "What the game is doing."
values = [{ name = "title", doc = "The title screen." }, { name = "play", doc = "Playing." }]

[[record]]
name = "Vec3"
since = "0.1"
doc = "A point."
fields = [
  { name = "x", type = "number", doc = "X." },
  { name = "y", type = "number", doc = "Y." },
  { name = "z", type = "number", doc = "Z." },
]

[[record]]
name = "Frame"
since = "0.1"
doc = "A frame."
fields = [{ name = "frame", type = "int", doc = "Its number." }, { name = "dt", type = "Seconds", doc = "Its length." }]

[[record]]
name = "SubscribeOptions"
since = "0.1"
options = true
doc = "What on() takes."
fields = []
"#;

const LONGSHOT: &str = r#"[namespace]
name = "longshot"
since = "0.1"
doc = "The API itself."

[[constant]]
name = "apiVersion"
type = "string"
value = "{api.version}"
since = "0.1"
doc = "The version."

[[function]]
name = "has"
since = "0.1"
permission = "none"
contexts = ["mod", "worker", "content"]
doc = "Whether a feature exists."
params = [{ name = "feature", type = "feature", doc = "Its name." }]
returns = { type = "bool", doc = "True when it does." }
"#;

const GAME: &str = r#"[namespace]
name = "game"
since = "0.1"
doc = "The game."

[[function]]
name = "flag"
since = "0.1"
permission = "state.read"
contexts = ["mod"]
doc = "A flag's value."
params = [{ name = "name", type = "string", doc = "The flag's name." }]
returns = { type = "int", doc = "Its value." }
throws = ["UnknownNameError"]
unknown_name = { list = "flags", param = "name" }

[[function]]
name = "mode"
since = "0.1"
permission = "none"
contexts = ["mod"]
doc = "What the game is doing."
returns = { type = "GameMode", doc = "The mode." }

[[function]]
name = "near"
since = "0.1"
permission = "state.read"
contexts = ["mod"]
doc = "Whether Link is near a point."
params = [{ name = "at", type = "Vec3", doc = "The point." }]
returns = { type = "bool", doc = "True when he is." }

[[event]]
name = "frame"
since = "0.1"
permission = "none"
phase = "acquire"
order = 0
payload = "Frame"
doc = "Each frame."
"#;

/// A repository of its own holding a small schema, in the target folder.
struct Repo {
    root: PathBuf,
}

impl Repo {
    fn new(name: &str) -> Self {
        let root = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("schema-test-{name}"));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("game/modapi/schema")).unwrap();
        let repo = Self { root };
        for (file, text) in [("api.toml", API), ("types.toml", TYPES), ("longshot.toml", LONGSHOT), ("game.toml", GAME)] {
            repo.write(file, text);
        }
        repo
    }

    fn write(&self, file: &str, text: &str) {
        std::fs::write(self.root.join("game/modapi/schema").join(file), text).unwrap();
    }

    /// Replaces `from` with `to` in a schema file.
    fn edit(&self, file: &str, from: &str, to: &str) {
        let path = self.root.join("game/modapi/schema").join(file);
        let text = std::fs::read_to_string(&path).unwrap();
        assert!(text.contains(from), "{file} has {from:?}");
        std::fs::write(path, text.replacen(from, to, 1)).unwrap();
    }

    fn load(&self) -> Result<Schema, SchemaError> {
        Schema::load(&self.root)
    }

    fn refused(&self) -> String {
        self.load().expect_err("the schema is refused").to_string()
    }
}

#[test]
fn a_small_schema_loads() {
    let s = Repo::new("loads").load().unwrap();
    assert_eq!(s.version, "0.1");
    let names: Vec<&str> = s.features.iter().map(|f| f.name.as_str()).collect();
    assert_eq!(names, ["game", "game.flag", "game.frame", "game.mode", "game.near"]);
    let flag = s.function("game.flag").unwrap();
    assert_eq!(flag.throws, ["ArgumentError", "ContextError", "PermissionError", "NotAvailableError", "UnknownNameError"]);
    assert_eq!(flag.unknown_name.as_ref().map(|u| u.index), Some(0));
    let has = s.function("has").unwrap();
    assert_eq!(has.feature, None);
    assert_eq!(has.throws, ["ArgumentError", "ContextError"]);
    assert_eq!(s.namespace("longshot").unwrap().constants[0].value.as_deref(), Some("0.1"));
    assert_eq!(s.modules[1].ns.as_deref(), Some("game"));
}

#[test]
fn the_hash_is_over_each_files_name_and_text_with_crlf_made_lf() {
    let repo = Repo::new("hash");
    repo.write("game.toml", &GAME.replace('\n', "\r\n"));
    let s = repo.load().unwrap();
    let mut files = vec![("api.toml", API), ("game.toml", GAME), ("longshot.toml", LONGSHOT), ("types.toml", TYPES)];
    files.sort_unstable();
    let mut h = sha256::Sha256::new();
    for (name, text) in files {
        h.update(name.as_bytes());
        h.update(b"\0");
        h.update(text.as_bytes());
        h.update(b"\0");
    }
    assert_eq!(s.hash, h.hex());
    assert_eq!(
        schema::schema_hash(&[("a.toml".to_owned(), b"x\r\ny\r".to_vec())]),
        sha256::hex(b"a.toml\0x\ny\r\0")
    );
}

#[test]
fn refusals_name_the_place_and_the_reason() {
    let repo = Repo::new("refusals");
    repo.edit("game.toml", "permission = \"state.read\"", "permission = \"nope\"");
    assert_eq!(repo.refused(), "game.toml [[function]] #1: unknown permission 'nope' (declare it in api.toml, or 'none')");

    let repo = Repo::new("refusals-twice");
    repo.edit("game.toml", "name = \"mode\"", "name = \"flag\"");
    assert_eq!(repo.refused(), "game.toml [[function]] #2: 'flag' is already a member of game");

    let repo = Repo::new("refusals-key");
    repo.edit("game.toml", "name = \"mode\"", "name = \"mode\"\ncolour = \"red\"");
    assert_eq!(
        repo.refused(),
        "game.toml [[function]] #2: unknown key(s) colour (allowed: name, since, permission, contexts, doc, params, returns, \
         throws, cache, unknown_name, ts, method, features)"
    );

    let repo = Repo::new("refusals-unit");
    repo.edit("types.toml", "type = \"Seconds\"", "type = \"number\"");
    assert_eq!(repo.refused(), "unit Seconds: nothing in the schema uses it; declare it with its first user");

    let repo = Repo::new("refusals-since");
    repo.edit("game.toml", "name = \"mode\"\nsince = \"0.1\"", "name = \"mode\"\nsince = \"0.2\"");
    assert_eq!(repo.refused(), "game.toml [[function]] #2: since '0.2' is newer than the API's version 0.1");

    let repo = Repo::new("refusals-worker");
    repo.edit("game.toml", "contexts = [\"mod\"]", "contexts = [\"mod\", \"worker\"]");
    assert_eq!(
        repo.refused(),
        "game.toml [[function]] #1: only longshot, log and files are callable from a worker or the content module (spec 7.4, 6.2)"
    );

    let repo = Repo::new("refusals-unknown-name");
    repo.edit("game.toml", "unknown_name = { list = \"flags\", param = \"name\" }\n", "");
    assert_eq!(
        repo.refused(),
        "game.toml [[function]] #1: a function that throws UnknownNameError says which list and which argument (unknown_name), and only it"
    );

    let repo = Repo::new("refusals-field");
    repo.edit("types.toml", "{ name = \"z\", type = \"number\"", "{ name = \"z\", type = \"bytes\"");
    assert_eq!(repo.refused(), "record Vec3 field z: a record field cannot be bytes yet");

    let repo = Repo::new("refusals-order");
    repo.edit("game.toml", "[[event]]", "[[event]]\nname = \"tick\"\nsince = \"0.1\"\npermission = \"none\"\nphase = \"acquire\"\norder = 0\npayload = \"Frame\"\ndoc = \"Again.\"\n\n[[event]]");
    assert_eq!(repo.refused(), "phase acquire: two events share an order");

    let repo = Repo::new("refusals-file");
    repo.write("stray.toml", "[namespace]\nname = \"stray\"\nsince = \"0.1\"\ndoc = \"x\"\n");
    assert_eq!(repo.refused(), "game/modapi/schema: file(s) not in api.toml's namespaces: stray.toml");

    let repo = Repo::new("refusals-toml");
    repo.write("game.toml", "[namespace\n");
    assert!(repo.refused().starts_with("game.toml: "));
}

/// The repository's root, three folders above this crate.
fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

#[test]
fn the_repositorys_schema_loads() {
    let s = Schema::load(&repository()).unwrap();
    assert_eq!(s.version, "0.1");
    assert_eq!(s.namespaces[0].name, "longshot");
    assert!(s.function("game.flags.get").is_some());
    assert!(s.function("permissions.request").is_some_and(|f| f.is_async));
    assert!(s.handles.iter().any(|h| h.name == "Actor" && !h.methods.is_empty()));
    assert!(!s.permissions.iter().any(|p| p.name == "native"));
}
