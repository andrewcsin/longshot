//! Makes the site table from `game/sites.def` (and each site's form from the site tables, `game/sites/sites.toml` and
//! the built-in mods' `game/mods/<name>/sites.toml`). A built-in mod's own site that is not a data rule and has no
//! line in `sites.def` gets one made from its definition, as a `HOS_SITE` line (after the file's, in the mods'
//! folders' order): the mod's folder says the site is the game's, and the mod puts its handler on it by name.
//!
//! For each site the lifted code names two symbols, which must be defined with exactly these names:
//! `hos_site_on_<ident>` (a byte: the hook calls the slot when it is not 0) and `hos_site_fn_<ident>` (the slot: the
//! function the hook calls). This writes them as `#[unsafe(no_mangle)]` statics, with the site's dispatcher and its
//! entry in the table the runtime works from. Values (`HOS_VALUE`) are the host's variables, declared `extern`;
//! tables (`HOS_TABLE`) are defined here, with their readers' counters.
//!
//! The output is `$OUT_DIR/sites_gen.rs`, included by `src/table.rs`.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

/// One line of sites.def.
enum Line {
    Site { ident: String, name: String, engine: Option<String> },
    Value { name: String, ty: String, symbol: String },
    Table { ident: String, name: String, symbol: String },
    Outcome { name: String },
}

/// The arguments of a `HOS_X(...)` line, split on commas, quotes taken off.
fn args_of(line: &str) -> Option<(String, Vec<String>)> {
    let line = line.trim();
    if !line.starts_with("HOS_") {
        return None;
    }
    let open = line.find('(')?;
    let close = line.rfind(')')?;
    let kind = line[..open].to_owned();
    let args = line[open + 1..close].split(',').map(|a| a.trim().trim_matches('"').to_owned()).collect();
    Some((kind, args))
}

fn parse_def(text: &str) -> Vec<Line> {
    let mut out = Vec::new();
    let mut in_comment = false;
    for raw in text.lines() {
        let mut line = raw.trim();
        if in_comment {
            match line.find("*/") {
                Some(end) => {
                    in_comment = false;
                    line = line[end + 2..].trim();
                }
                None => continue,
            }
        }
        if line.starts_with("/*") {
            if !line.contains("*/") {
                in_comment = true;
            }
            continue;
        }
        let Some((kind, a)) = args_of(line) else { continue };
        let line = match (kind.as_str(), a.as_slice()) {
            ("HOS_SITE" | "HOS_VSLOT", [ident, name]) => {
                Line::Site { ident: ident.clone(), name: name.clone(), engine: None }
            }
            ("HOS_SITE_ENGINE", [ident, name, f]) => {
                Line::Site { ident: ident.clone(), name: name.clone(), engine: Some(f.clone()) }
            }
            ("HOS_VALUE", [_ident, name, ty, symbol]) => {
                Line::Value { name: name.clone(), ty: ty.clone(), symbol: symbol.clone() }
            }
            ("HOS_TABLE", [ident, name, symbol]) => {
                Line::Table { ident: ident.clone(), name: name.clone(), symbol: symbol.clone() }
            }
            ("HOS_SITE_OUTCOME", [_ident, name]) => Line::Outcome { name: name.clone() },
            _ => panic!("game/sites.def: a line build.rs does not know: {raw}"),
        };
        out.push(line);
    }
    out
}

/// What the site table says of a site: its form (the `at` key, entry by default), whether it runs on the serial
/// thread, whether an entry site can return, and its arguments as the table writes them.
struct Form {
    at: String,
    serial: bool,
    can_return: bool,
    args: String,
}

fn parse_forms(path: &Path) -> BTreeMap<String, Form> {
    let mut out = BTreeMap::new();
    let Ok(text) = std::fs::read_to_string(path) else { return out };
    let Ok(doc) = text.parse::<toml::Table>() else { return out };
    let Some(sites) = doc.get("site").and_then(toml::Value::as_array) else { return out };
    for s in sites {
        let Some(t) = s.as_table() else { continue };
        let Some(name) = t.get("name").and_then(toml::Value::as_str) else { continue };
        let at = t.get("at").and_then(toml::Value::as_str).unwrap_or("entry").to_owned();
        let serial = t.get("thread").and_then(toml::Value::as_str) == Some("serial");
        let can_return = t.get("can_return").and_then(toml::Value::as_bool).unwrap_or(false);
        let args = t
            .get("args")
            .and_then(toml::Value::as_array)
            .map(|a| a.iter().filter_map(toml::Value::as_str).collect::<Vec<_>>().join(" "))
            .unwrap_or_default();
        out.insert(name.to_owned(), Form { at, serial, can_return, args });
    }
    out
}

/// The names of the sites a built-in mod's table defines that are not data rules (a rule has no flag or slot: its
/// value's or table's line is in `sites.def`).
fn slot_sites(path: &Path) -> Vec<String> {
    let Ok(text) = std::fs::read_to_string(path) else { return Vec::new() };
    let doc: toml::Table = text.parse().unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    doc.get("site")
        .and_then(toml::Value::as_array)
        .into_iter()
        .flatten()
        .filter_map(toml::Value::as_table)
        .filter(|t| !t.contains_key("rule"))
        .filter_map(|t| t.get("name").and_then(toml::Value::as_str).map(str::to_owned))
        .collect()
}

fn rust_int(c_type: &str) -> &'static str {
    match c_type {
        "uint8_t" | "int8_t" => "AtomicU8",
        "uint16_t" | "int16_t" => "AtomicU16",
        "uint32_t" | "int32_t" | "float" => "AtomicU32",
        "uint64_t" | "int64_t" | "double" => "AtomicU64",
        other => panic!("game/sites.def: a value of type {other}, which build.rs cannot make atomic"),
    }
}

fn form_variant(at: &str) -> &'static str {
    match at {
        "entry" => "Entry",
        "return" => "Return",
        "after" => "After",
        "before" => "Before",
        "replace" => "Replace",
        "branch" => "Branch",
        "allow" => "Allow",
        "jump" => "Jump",
        other => panic!("game/sites/sites.toml: a site at {other:?}, which build.rs does not know"),
    }
}

/// Each `<dir>/<build id>/locations.toml`: its `build`, and the `name` of each `[[site]]`, sorted by build.
fn placed_tables(dir: &Path) -> Vec<(String, Vec<String>)> {
    println!("cargo::rerun-if-changed={}", dir.display());
    let mut out = Vec::new();
    let Ok(entries) = std::fs::read_dir(dir) else { return out };
    for e in entries.flatten() {
        let path = e.path().join("locations.toml");
        let Ok(text) = std::fs::read_to_string(&path) else { continue };
        println!("cargo::rerun-if-changed={}", path.display());
        let value = |line: &str, key: &str| {
            let rest = line.strip_prefix(key)?.trim_start().strip_prefix('=')?.trim();
            let rest = rest.split('#').next()?.trim();
            rest.strip_prefix('"')?.strip_suffix('"').map(str::to_owned)
        };
        let mut build = None;
        let mut names = Vec::new();
        let mut in_site = false;
        for line in text.lines().map(str::trim) {
            if line.starts_with("[[") {
                in_site = line == "[[site]]";
            } else if in_site {
                if let Some(n) = value(line, "name") {
                    names.push(n);
                }
            } else if build.is_none() {
                build = value(line, "build");
            }
        }
        if let Some(b) = build {
            names.sort();
            names.dedup();
            out.push((b.to_ascii_lowercase(), names));
        }
    }
    out.sort();
    out
}

fn main() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR"));
    let game = manifest.join("../..");
    let def_path = game.join("sites.def");
    // (the site table moves to game/sites/ with the game/ boundary; until then it is the host's)
    let toml_path = [game.join("sites/sites.toml"), game.join("../host/game/sites.toml")]
        .into_iter()
        .find(|p| p.exists())
        .unwrap_or_else(|| game.join("sites/sites.toml"));
    println!("cargo::rerun-if-changed={}", def_path.display());
    println!("cargo::rerun-if-changed={}", toml_path.display());

    let def = std::fs::read_to_string(&def_path).expect("game/sites.def is read");
    let mut lines = parse_def(&def);
    let mut forms = parse_forms(&toml_path);
    // (the built-in mods' own sites: game/mods/<name>/sites.toml, as the lifter gathers them, builder/crates/sites
    // Tables::definition_files)
    let mods = game.join("mods");
    println!("cargo::rerun-if-changed={}", mods.display());
    let mut own: Vec<PathBuf> = std::fs::read_dir(&mods)
        .into_iter()
        .flatten()
        .filter_map(Result::ok)
        .map(|e| e.path().join("sites.toml"))
        .filter(|p| p.is_file())
        .collect();
    own.sort();
    for path in own {
        println!("cargo::rerun-if-changed={}", path.display());
        forms.extend(parse_forms(&path));
        for name in slot_sites(&path) {
            if !lines.iter().any(|l| matches!(l, Line::Site { name: n, .. } if *n == name)) {
                lines.push(Line::Site { ident: name.replace('.', "_"), name, engine: None });
            }
        }
    }
    let outcome: Vec<&str> =
        lines.iter().filter_map(|l| if let Line::Outcome { name } = l { Some(name.as_str()) } else { None }).collect();

    let mut o = String::new();
    o.push_str("// Generated by game/crates/game-sites/build.rs from game/sites.def: do not edit.\n\n");

    // ---- sites ----
    let mut entries = String::new();
    let mut n = 0usize;
    for l in &lines {
        let Line::Site { ident, name, engine } = l else { continue };
        let i = n;
        n += 1;
        writeln!(
            o,
            "#[unsafe(no_mangle)]\n#[doc = \"The flag of the site `{name}`: the hook calls its slot when it is not 0.\"]\n\
             pub static hos_site_on_{ident}: AtomicU8 = AtomicU8::new(0);"
        )
        .unwrap();
        writeln!(
            o,
            "#[unsafe(no_mangle)]\n#[doc = \"The slot of the site `{name}`: the function its hook calls.\"]\n\
             pub static hos_site_fn_{ident}: AtomicPtr<()> = AtomicPtr::new(crate::slot::NONE);"
        )
        .unwrap();
        writeln!(
            o,
            "#[allow(non_snake_case, reason = \"named after the site's identifier in sites.def\")]\n\
             unsafe extern \"C\" fn dispatch_{ident}(c: *mut Ctx) -> c_int {{ crate::chain::dispatch({i}, c) }}\n\
             #[allow(non_snake_case, reason = \"named after the site's identifier in sites.def\")]\n\
             unsafe extern \"C\" fn plain_{ident}(c: *mut Ctx) -> c_int {{ crate::chain::plain({i}, c) }}\n"
        )
        .unwrap();
        let form = match forms.get(name) {
            Some(f) => format!(
                "Some(SiteForm {{ form: Form::{}, serial: {}, can_return: {}, args: {:?} }})",
                form_variant(&f.at),
                f.serial,
                f.can_return,
                f.args
            ),
            None => "None".to_owned(),
        };
        writeln!(
            entries,
            "    SiteDef {{ name: {name:?}, on: &hos_site_on_{ident}, slot: &hos_site_fn_{ident}, \
             dispatch: dispatch_{ident}, plain: plain_{ident}, outcome: {}, engine: {:?}, form: {form} }},",
            outcome.contains(&name.as_str()),
            engine.as_deref().unwrap_or("")
        )
        .unwrap();
    }
    writeln!(o, "/// How many sites the host knows.\npub const SITE_COUNT: usize = {n};\n").unwrap();
    // ---- each build's placed sites (game/sites/<build id>/locations.toml): what the lift puts hooks at ----
    o.push_str(
        "/// Each game build's site table: its id, and the names of the sites it places (the lift hooks only those).\n",
    );
    o.push_str("pub static PLACED: &[(&str, &[&str])] = &[\n");
    for (build, names) in placed_tables(&game.join("sites")) {
        writeln!(o, "    ({build:?}, &{names:?}),").unwrap();
    }
    o.push_str("];\n\n");
    writeln!(
        o,
        "/// Every site, in game/sites.def's order, then the built-in mods' own.\npub(crate) static SITES: [SiteDef; SITE_COUNT] = [\n{entries}];\n"
    )
    .unwrap();

    // ---- values: the host's variables ----
    let mut externs = String::new();
    let mut real_fns = String::new();
    let mut fakes = String::new();
    let mut vals = String::new();
    let mut nv = 0usize;
    for l in &lines {
        let Line::Value { name, ty, symbol } = l else { continue };
        let at = rust_int(ty);
        let i = nv;
        nv += 1;
        writeln!(externs, "        pub(super) static {symbol}: {at};").unwrap();
        writeln!(
            real_fns,
            "    /// The host's `{symbol}`.\n    pub(crate) fn {symbol}() -> &'static {at} {{\n        \
             // SAFETY: the host's variable, defined by the C feature that owns it, lives for the whole run and is \
             only ever accessed atomically.\n        unsafe {{ &ffi::{symbol} }}\n    }}"
        )
        .unwrap();
        writeln!(
            fakes,
            "    static {symbol}_CELL: {at} = {at}::new(0);\n    /// The stand-in for the host's `{symbol}`.\n    \
             pub(crate) fn {symbol}() -> &'static {at} {{\n        &{symbol}_CELL\n    }}"
        )
        .unwrap();
        let cell = match at {
            "AtomicU8" => "U8",
            "AtomicU16" => "U16",
            "AtomicU32" => "U32",
            _ => "U64",
        };
        writeln!(o, "fn value_cell_{i}() -> ValueCell {{\n    ValueCell::{cell}(values_host::{symbol}())\n}}").unwrap();
        writeln!(vals, "    ValueDef {{ name: {name:?}, cell: value_cell_{i} }},").unwrap();
    }
    writeln!(
        o,
        "#[cfg(not(any(test, feature = \"fake\")))]\n#[allow(non_upper_case_globals)]\nmod values_host {{\n    \
         use core::sync::atomic::*;\n    // (the host's own variables: their storage is the C feature's that owns each)\n    \
         mod ffi {{\n        use core::sync::atomic::*;\n        unsafe extern \"C\" {{\n{externs}        }}\n    }}\n\
         {real_fns}\n}}\n"
    )
    .unwrap();
    writeln!(
        o,
        "#[cfg(any(test, feature = \"fake\"))]\n#[allow(non_upper_case_globals)]\nmod values_host {{\n    \
         use core::sync::atomic::*;\n    // (game-free tests: the values as variables of their own)\n{fakes}\n}}\n"
    )
    .unwrap();
    writeln!(o, "/// How many values the host has.\npub const VALUE_COUNT: usize = {nv};\n").unwrap();
    writeln!(
        o,
        "/// Every value, in game/sites.def's order.\npub(crate) static VALUES: [ValueDef; VALUE_COUNT] = [\n{vals}];\n"
    )
    .unwrap();

    // ---- tables: defined here ----
    let mut tabs = String::new();
    let mut nt = 0usize;
    for l in &lines {
        let Line::Table { ident, name, symbol } = l else { continue };
        nt += 1;
        writeln!(
            o,
            "#[unsafe(no_mangle)]\n#[doc = \"The table of the rule `{name}`: null while it is off.\"]\n\
             pub static {symbol}: AtomicPtr<c_void> = AtomicPtr::new(core::ptr::null_mut());\n\
             #[unsafe(no_mangle)]\n#[doc = \"The readers of the table of `{name}` now.\"]\n\
             pub static hos_table_readers_{ident}: AtomicU32 = AtomicU32::new(0);"
        )
        .unwrap();
        writeln!(tabs, "    TableDef {{ name: {name:?}, at: &{symbol}, readers: &hos_table_readers_{ident} }},")
            .unwrap();
    }
    writeln!(o, "/// How many tables the data rules read.\npub const TABLE_COUNT: usize = {nt};\n").unwrap();
    writeln!(
        o,
        "/// Every table, in game/sites.def's order.\npub(crate) static TABLES: [TableDef; TABLE_COUNT] = [\n{tabs}];"
    )
    .unwrap();

    // every outcome line names a site above it
    for name in &outcome {
        assert!(
            lines.iter().any(|l| matches!(l, Line::Site { name: n, .. } if n == name)),
            "game/sites.def: HOS_SITE_OUTCOME names {name}, which has no HOS_SITE line"
        );
    }

    let out_dir = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR"));
    std::fs::write(out_dir.join("sites_gen.rs"), o).expect("sites_gen.rs is written");
    std::fs::write(out_dir.join("modsite_gen.rs"), modsite_slots()).expect("modsite_gen.rs is written");
}

/// Slots in the mods' sites' pool (`src/modsite.rs` `SLOTS`, the builder's `sites::modsites::SLOTS`).
const MODSITE_SLOTS: usize = 256;

/// The mods' sites' pool as the lifted code names it: slot `k` is placed as the site `modsite.s<k>`, so its hook tests
/// `hos_site_on_modsite_s<k>` and calls `hos_site_fn_modsite_s<k>` (a trampoline that calls `hos_modsite_call(c, k)`),
/// and a data rule reads `hos_modsite_value_<k>` (`sites::modsites` in the builder). `$OUT_DIR/modsite_gen.rs`,
/// included by `src/modsite.rs`.
fn modsite_slots() -> String {
    let mut o = String::from("// Generated by game/crates/game-sites/build.rs: do not edit.\n\n");
    let (mut on, mut value) = (String::new(), String::new());
    for k in 0..MODSITE_SLOTS {
        writeln!(
            o,
            "#[unsafe(no_mangle)]\n#[doc = \"The flag of the mods' site slot {k}: its hook calls the slot when it is not 0.\"]\n\
             pub static hos_site_on_modsite_s{k}: AtomicU8 = AtomicU8::new(0);\n\
             #[unsafe(no_mangle)]\n#[doc = \"The slot of the mods' site slot {k}: its trampoline, never changed.\"]\n\
             pub static hos_site_fn_modsite_s{k}: AtomicPtr<()> = AtomicPtr::new(slot_{k} as *mut ());\n\
             #[unsafe(no_mangle)]\n#[doc = \"The data rule's factor of the mods' site slot {k} (a float's bits; 0 off).\"]\n\
             pub static hos_modsite_value_{k}: AtomicU32 = AtomicU32::new(0);\n\
             unsafe extern \"C\" fn slot_{k}(c: *mut Ctx) -> c_int {{\n    \
             // SAFETY: the lifted hook's context, handed on as it came.\n    \
             unsafe {{ hos_modsite_call(c, {k}) }}\n}}"
        )
        .unwrap();
        writeln!(on, "    &hos_site_on_modsite_s{k},").unwrap();
        writeln!(value, "    &hos_modsite_value_{k},").unwrap();
    }
    writeln!(o, "/// Each slot's flag.\npub(crate) static ON: [&AtomicU8; SLOTS] = [\n{on}];").unwrap();
    writeln!(o, "/// Each slot's data rule's factor.\npub(crate) static VALUE: [&AtomicU32; SLOTS] = [\n{value}];")
        .unwrap();
    o
}
