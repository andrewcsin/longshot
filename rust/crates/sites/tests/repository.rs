//! The repository's own tables (`host/game`): every build's locations read with its definitions, every site with its
//! line in the host's list, and every engine site placed by a table. Game-free: the tables hold names, offsets and a
//! few masked words per site, nothing else of the game.

use sites::{HostList, Tables, ident, is_name, load, parse_definitions};
use std::path::PathBuf;

/// The build the repository supports (the one table it must have).
const SUPPORTED: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

fn game() -> PathBuf {
    PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../host/game"))
}

fn host_text() -> String {
    std::fs::read_to_string(game().join("sites.def")).unwrap()
}

fn builds() -> Vec<String> {
    let mut b: Vec<String> = std::fs::read_dir(game().join("sites"))
        .unwrap()
        .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
        .collect();
    b.sort();
    b
}

#[test]
fn every_table_reads_and_has_its_host_lines() {
    let tables = Tables::new(game());
    let host = tables.host().unwrap().expect("host/game/sites.def");
    let builds = builds();
    assert!(builds.iter().any(|b| b == SUPPORTED), "no table for the supported build");
    let defs_path = tables.definitions();
    let defs = parse_definitions(&std::fs::read_to_string(&defs_path).unwrap(), "host/game/sites.toml").unwrap();
    let mut placed = std::collections::BTreeSet::new();
    for b in &builds {
        assert!(b.len() == 40 && b.chars().all(|c| matches!(c, '0'..='9' | 'a'..='f')), "{b}: not a build id");
        let sites = load(&tables, b, Some(&host)).unwrap().unwrap_or_else(|| panic!("{b} has no locations.toml"));
        for s in &sites {
            placed.insert(s.name.clone());
            match s.code().and_then(|c| c.rule.as_ref()) {
                // (an inline rule has no flag or slot: the value it reads has its line)
                Some(r) => assert!(host.values.contains_key(&r.value), "{}: no HOS_VALUE line for {}", s.name, r.value),
                None => assert_eq!(host.sites.get(&s.ident()), Some(&s.name), "{}: no HOS_SITE line", s.name),
            }
            // (as few words as find it: docs/dev/reference/hooks.md, what the repository may hold)
            if let Some(sig) = s.code().and_then(|c| c.signature.as_ref()) {
                assert!(sig.len() <= 8, "{}: a signature of {} words", s.name, sig.len());
            }
        }
        // (each required definition is located in every build: load would stop otherwise; and only defined ones)
        let mut want: Vec<&str> = defs
            .iter()
            .filter_map(|d| {
                let name = d.get("name").and_then(|v| v.as_str())?;
                let required = d.get("require").and_then(|v| v.as_bool()).unwrap_or(true);
                (required || sites.iter().any(|s| s.name == name)).then_some(name)
            })
            .collect();
        let mut got: Vec<&str> = sites.iter().map(|s| s.name.as_str()).collect();
        want.sort_unstable();
        got.sort_unstable();
        assert_eq!(got, want, "{b}");
    }
    // (every engine callback's site is a row of a table, or nothing places its hook and the feature is silently gone)
    assert!(!host.engine.is_empty(), "host/game/sites.def has no HOS_SITE_ENGINE line: this check reads it wrong");
    let unplaced: Vec<&String> = host.engine.iter().filter(|n| !placed.contains(*n)).collect();
    assert!(unplaced.is_empty(), "HOS_SITE_ENGINE lines whose site no table has: {unplaced:?}");
    // (each definition has its host line, or is a rule)
    for d in &defs {
        let name = d.get("name").and_then(|v| v.as_str()).unwrap();
        assert!(host.sites.values().any(|n| n == name) || d.contains_key("rule"), "{name}: no host line");
    }
}

#[test]
fn the_host_list_names_each_site_once() {
    let text = host_text();
    let lines: Vec<(String, String)> = text
        .lines()
        .filter_map(|l| l.strip_prefix("HOS_SITE_ENGINE(").or_else(|| l.strip_prefix("HOS_SITE(")))
        .map(|rest| {
            let mut a = rest.splitn(3, ',');
            let i = a.next().unwrap().trim().to_string();
            let n = a.next().unwrap_or_default().trim().trim_end_matches(')').trim_matches('"').to_string();
            (i, n)
        })
        .collect();
    assert!(!lines.is_empty());
    let idents: std::collections::BTreeSet<&String> = lines.iter().map(|(i, _)| i).collect();
    assert_eq!(idents.len(), lines.len(), "an identifier named twice in host/game/sites.def");
    for (i, n) in &lines {
        assert!(is_name(n), "{n}: not a site name");
        assert_eq!(&ident(n), i, "{n}: its identifier is not {i}");
    }
    // (the list's reader sees every one of them)
    assert_eq!(HostList::parse(&text).sites.len(), lines.len());
}
