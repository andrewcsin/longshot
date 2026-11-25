//! The game's hook sites (docs/dev/reference/hooks.md), as the lifter reads and places them: the port of nx2/hooks.py's
//! reader, resolver and placement.
//!
//! - [`load`] (site-table's): every owner's sites (`game/sites/sites.toml`, the built-in mods'
//!   `game/mods/<name>/sites.toml`) as the build has them (each site's `builds.<id>`), every rule of the format checked
//!   before anything is placed; [`find_unlocated`]: those with no entry for the build found by their signature alone;
//! - [`resolve()`]: each site's signature found exactly once in its module's code, and its guards there;
//! - [`locate()`]: each site found only with the lift's functions (another site's function, an anchor, a fingerprint);
//! - [`place()`]: each site checked against the lift and placed, as data: a [`Placed`] per site, the form's point
//!   and what its hook does, for the mid IR to turn into an edit;
//! - [`named()`]: the build's named locations (the core's `[[location]]` tables) checked against the image, the lift and the
//!   game's list, for `gen/locations.c` ([`locations_c`]).
//!
//! - [`modsites`]: the mods' own sites (a manifest mod's `sites.toml`), placed after the game's, each mod whole or
//!   not at all, and the game folder's `mod_sites.txt`.
//!
//! [`apply`] does all of it for an image and a plan, and checks the host's list (`game/sites.def`) for every
//! site's slot, every rule's value, and its `HOS_SITE_OUTCOME` lines against the sites that change the outcome on a
//! worker thread. Nothing here matches lifted text.

mod code;
pub mod modsites;
mod named;
mod place;
mod resolve;
pub mod vslot;

pub use code::{Function, InsnKind, Lift, Space};
pub use named::{Named, NamedKind, check_named, game_list, locations_c, main_data, parse_named};
pub use place::{Hook, Placed, Placement, Point, place, summary};
pub use resolve::{Found, Location, locate, resolve, string_addresses};
pub use site_table::table::{
    Anchor, AnchorKind, Arg, ArgType, CodeSite, End, Fingerprint, Form, Guard, Kind, Part, RegClass, Returns, Rule,
    RuleUse, Shape, Site, TABLE_TYPE, TableError, Thread, check_site, function_address, ident, is_name, join,
    parse_definitions, table_readers,
};
pub use site_table::{
    BUILD_ENTRY_KEYS, HostList, HostValue, MAX_WORDS, MaskedWord, Row, Signature, build_entry, for_build, found_alone,
    is_build_key, names_build, parse_rows,
};

use cfg::plan::Plan;
use image::Image;
use std::path::PathBuf;

// (the tables' reader, site-table's: `crate::table` in this crate)
use site_table::table;

pub use site_table::{CORE, LeftOut, Loaded, ReadError, Tables, load};

/// Why the sites cannot be placed: the lift stops, naming every site at fault (a hook is never placed by guess).
#[derive(Debug, thiserror::Error)]
pub enum ResolveError {
    /// A table that does not follow the format.
    #[error("hooks: {0}")]
    Table(#[from] TableError),
    /// A table's file could not be read.
    #[error("hooks: {path}: {source}")]
    Io {
        /// The file.
        path: PathBuf,
        /// Why.
        source: std::io::Error,
    },
    /// What the host's list lacks, or a site the lifter cannot place yet.
    #[error("hooks: {0}")]
    Host(String),
    /// Sites whose signatures do not resolve exactly once in the module's code (a line each).
    #[error(
        "hooks: {} site(s) of the table do not resolve exactly once, so the build stops (a hook is never placed by \
         guess):\n{}\nThe signature is the code the hook expects; this game's code differs there. The ExeFS patch mods \
         are written into the code first: one that stops a site on its own is refused before the lift \
         (game-files's patch check, its kind \"refused\"), so here it is several together, or none: turn the code mods off \
         and build again to tell. Otherwise the table needs the site found again (docs/dev/reference/hooks.md)",
        .0.len(),
        .0.join("\n")
    )]
    Signatures(Vec<String>),
    /// Sites not found exactly once with the lift's functions (a line each).
    #[error(
        "hooks: {} site(s) of the table do not resolve exactly once in the lift, so the build stops (a hook is never \
         placed by guess):\n{}\nThe table needs the site found again (docs/dev/reference/hooks.md)",
        .0.len(),
        .0.join("\n")
    )]
    InTheLift(Vec<String>),
    /// Found sites that do not fit the lift (a line each).
    #[error("hooks: {} site(s) do not fit the lift:\n{}", .0.len(), .0.join("\n"))]
    DoNotFit(Vec<String>),
    /// Named locations that do not fit the image, the lift or the game's list (a line each).
    #[error(
        "hooks: {} named location(s) do not fit the image:\n{}\nA location names a function or a datum of one build: \
         this game's differ there, or the table is wrong (docs/dev/reference/hooks.md)",
        .0.len(),
        .0.join("\n")
    )]
    Named(Vec<String>),
}

impl From<ReadError> for ResolveError {
    fn from(e: ReadError) -> Self {
        match e {
            ReadError::Table(e) => ResolveError::Table(e),
            ReadError::Io { path, source } => ResolveError::Io { path, source },
        }
    }
}

/// The sites of `loaded` with no entry for the build ([`Site::located`] false) found by their signature alone, each
/// exactly once in its module's code with its guards there, their function set: the rest as they were. A site not
/// found so is the build's to judge, as one with no place at all ([`site_table::load`]): an optional one is left out,
/// a built-in mod's required one leaves all of that mod's sites out (with why, into `loaded.left_out`), and the core's
/// required one makes the build one the tables do not support (`None`).
pub fn find_unlocated(mut loaded: Loaded, image: &Image) -> Option<Loaded> {
    let mut lost: Vec<(usize, String)> = Vec::new();
    for (i, s) in loaded.sites.iter_mut().enumerate() {
        if s.located {
            continue;
        }
        let Some(space) = Space::of(image, &s.module) else {
            lost.push((i, format!("{}: the image has no module {}", s.name, s.module)));
            continue;
        };
        let Kind::Code(c) = &mut s.kind else { continue };
        let Some(sig) = &c.signature else { continue };
        let hits = sig.find(&space.code, space.base, 2);
        let entry = match hits[..] {
            [hit] => hit.wrapping_add_signed(-c.signature_offset),
            [] => {
                lost.push((
                    i,
                    format!("{}: no builds entry for this game build, and its signature is not in its code", s.name),
                ));
                continue;
            }
            _ => {
                lost.push((
                    i,
                    format!(
                        "{}: no builds entry for this game build, and its signature is in its code more than once",
                        s.name
                    ),
                ));
                continue;
            }
        };
        let differs = c.guards.iter().find(|g| {
            !space.index(entry.wrapping_add(g.offset)).is_some_and(|k| g.signature.matches_at(&space.code, k))
        });
        if let Some(g) = differs {
            lost.push((
                i,
                format!("{}: its signature finds f_{entry:08x}, but its guard at +{:#x} differs", s.name, g.offset),
            ));
            continue;
        }
        c.function = entry;
        s.located = true;
    }
    let mut out_owners: Vec<String> = Vec::new();
    let mut drop = vec![false; loaded.sites.len()];
    for (i, why) in &lost {
        let (site, owner) = (&loaded.sites[*i], loaded.owners[*i].clone());
        if !site.require {
            drop[*i] = true;
        } else if owner == CORE {
            return None;
        } else if !out_owners.contains(&owner) {
            loaded.left_out.push(LeftOut { owner: owner.clone(), why: format!("not found in this game build: {why}") });
            out_owners.push(owner);
        }
    }
    let keep: Vec<bool> = loaded.owners.iter().zip(&drop).map(|(o, d)| !d && !out_owners.contains(o)).collect();
    let mut k = keep.iter();
    loaded.sites.retain(|_| *k.next().unwrap_or(&false));
    let mut k = keep.iter();
    loaded.owners.retain(|_| *k.next().unwrap_or(&false));
    Some(loaded)
}

/// The build's tables read, resolved and placed, for an image and the lift's functions. `None` when the tables have no
/// locations for the image's build. Each site needs its host line (a flag and a slot, or a rule's value of the rule's
/// type), or the game would not link.
pub fn apply(tables: &Tables, image: &Image, plan: &Plan) -> Result<Option<(Vec<Site>, Placement)>, ResolveError> {
    let build_id = image.module("main").map(|m| m.build_id.clone()).unwrap_or_default();
    let host = tables.host()?;
    let Some(loaded) = load(tables, &build_id, host.as_ref())? else { return Ok(None) };
    let Some(loaded) = find_unlocated(loaded, image) else { return Ok(None) };
    let host = host.unwrap_or_default();
    let sites = loaded.sites;
    let missing: Vec<&str> = sites
        .iter()
        .filter(|s| s.code().is_none_or(|c| c.rule.is_none()) && host.sites.get(&s.ident()) != Some(&s.name))
        .map(|s| s.name.as_str())
        .collect();
    if !missing.is_empty() {
        return Err(ResolveError::Host(format!(
            "game/sites.def has no HOS_SITE line for {}: the game would not link",
            missing.join(", ")
        )));
    }
    let wrong: Vec<String> = sites
        .iter()
        .filter_map(|s| s.code()?.rule.as_ref().map(|r| (s, r)))
        // (a table's readers' counter is named by its line's identifier, which the rule names by the table's name)
        .filter(|(_, r)| {
            host.values.get(&r.value).is_none_or(|v| {
                v.ctype != r.rule.host_type() || (r.rule.reads_table() && v.ident != table::ident(&r.value))
            })
        })
        .map(|(s, r)| format!("{} ({})", s.name, r.value))
        .collect();
    if !wrong.is_empty() {
        return Err(ResolveError::Host(format!(
            "game/sites.def has no HOS_VALUE line of the rule's type (a HOS_TABLE line, its identifier the table's name's, \
             for a rule over a table) for {}: the game would not link",
            wrong.join(", ")
        )));
    }
    // (the host refuses run-time callbacks on the sites its HOS_SITE_OUTCOME lines name: one missing would take one.
    // The list is every build's, so every owner's sites count, those this build left out too)
    let decides: std::collections::BTreeMap<String, String> = tables
        .owned_definitions()?
        .iter()
        .filter(|(_, d)| site_table::row_decides_on_worker(d))
        .filter_map(|(_, d)| d.get("name").and_then(toml::Value::as_str).map(|n| (table::ident(n), n.to_owned())))
        .collect();
    if host.outcome != decides {
        let not_in = |a: &std::collections::BTreeMap<String, String>,
                      b: &std::collections::BTreeMap<String, String>| {
            let mut n: Vec<&str> = a.iter().filter(|(i, n)| b.get(*i) != Some(n)).map(|(_, n)| n.as_str()).collect();
            n.sort_unstable();
            if n.is_empty() { "none".to_string() } else { n.join(", ") }
        };
        return Err(ResolveError::Host(format!(
            "game/sites.def's HOS_SITE_OUTCOME lines are not the table's sites that change the game's outcome on a \
             worker thread: missing {}; not such a site {}",
            not_in(&decides, &host.outcome),
            not_in(&host.outcome, &decides)
        )));
    }
    // (a vslot site is hooked at run time, in its slot: nothing in the code, its slot checked here)
    vslot::locate(&sites, image, plan).map_err(ResolveError::DoNotFit)?;
    let lift = Lift::new(image, plan);
    let mut found = Found::new();
    let mut modules: Vec<&str> = sites.iter().map(|s| s.module.as_str()).collect();
    modules.sort_unstable();
    modules.dedup();
    for module in modules {
        let group: Vec<Site> = sites.iter().filter(|s| s.module == module).cloned().collect();
        let space = Space::of(image, module)
            .ok_or_else(|| ResolveError::Host(format!("the image has no module {module} with code")))?;
        found.extend(resolve(&group, &space)?);
        locate(&group, &lift, &mut found, &space)?;
    }
    let mut placement = place(&sites, &lift, &found, &host)?;
    for l in &loaded.left_out {
        placement.log.push(format!("hooks: {}: left out of this build, the mod held back: {}", l.owner, l.why));
    }
    Ok(Some((sites, placement)))
}

/// The build's named locations, checked: each a function the lift found or a datum in main's data, and each a name
/// the game's Rust reads (when its list, [`Tables::game_list`], is there). Empty when the core's file names none for
/// the image's build; the lift writes them into `gen/locations.c` either way ([`locations_c`]).
pub fn named(tables: &Tables, image: &Image, plan: &Plan) -> Result<Vec<Named>, ResolveError> {
    let build_id = image.module("main").map(|m| m.build_id.clone()).unwrap_or_default();
    let id: String = build_id.to_ascii_lowercase().chars().take(40).collect();
    let path = tables.definitions();
    if id.is_empty() || !path.is_file() {
        return Ok(Vec::new());
    }
    let mut locs = parse_named(&tables.read(&path)?, &tables.shown(&path), &id)?;
    // (each vslot site's slot, for the game to put its thunk in: `vslot.<name>`)
    let host = tables.host()?;
    let sites = load(tables, &id, host.as_ref())?.map(|l| l.sites).unwrap_or_default();
    let slots = vslot::locate(&sites, image, plan).map_err(ResolveError::DoNotFit)?;
    if locs.is_empty() {
        return Ok(slots);
    }
    let list_path = tables.game_list();
    let list = if list_path.is_file() { Some(game_list(&tables.read(&list_path)?)) } else { None };
    let bad = check_named(&locs, &|a| plan.functions.contains_key(&a), &main_data(image), list.as_ref());
    if !bad.is_empty() {
        return Err(ResolveError::Named(bad));
    }
    locs.extend(slots);
    Ok(locs)
}

#[cfg(test)]
mod tests;
