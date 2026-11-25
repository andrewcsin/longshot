//! The host's list of sites, `game/sites.def`: a flag byte and a callback slot for each site (`HOS_SITE`, and
//! `HOS_SITE_ENGINE` for a site the engine's own feature uses, on from the start), the values the inline rules read
//! (`HOS_VALUE`) and the tables (`HOS_TABLE`), and the sites that change the game's outcome on a worker thread (`HOS_SITE_OUTCOME`, which the host
//! refuses a callback set at run time). A built-in mod's own site that is not a data rule needs no line: its slot is
//! made from its definition ([`HostList::with_mod_sites`]). A site with neither would not link, so the lift stops first.

use std::collections::{BTreeMap, BTreeSet};

/// A value a data rule reads: its C identifier, C type and the variable that holds it. A table (`HOS_TABLE`) is one
/// of the type `table` ([`crate::table::TABLE_TYPE`]): its symbol the pointer, its readers' counter
/// `hos_table_readers_<ident>` (game/crates/game-sites/build.rs defines both).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HostValue {
    /// The value's C identifier.
    pub ident: String,
    /// Its C type (`uint32_t`, `uint64_t`; `table` for a table).
    pub ctype: String,
    /// The C variable the rule reads or writes.
    pub symbol: String,
}

/// What `sites.def` lists.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct HostList {
    /// Every site with a flag and a slot: its C identifier and its name.
    pub sites: BTreeMap<String, String>,
    /// The sites the engine's own features use (`HOS_SITE_ENGINE`), by name.
    pub engine: BTreeSet<String>,
    /// The rules' values and tables, by name.
    pub values: BTreeMap<String, HostValue>,
    /// The sites that change the game's outcome on a worker thread (`HOS_SITE_OUTCOME`): their C identifier and name.
    pub outcome: BTreeMap<String, String>,
}

/// The arguments of a line that is a call of `name(...)` at the line's start, split at its commas and trimmed.
fn call<'a>(line: &'a str, name: &str) -> Option<Vec<&'a str>> {
    let rest = line.strip_prefix(name)?.strip_prefix('(')?;
    let inner = &rest[..rest.find(')')?];
    Some(inner.split(',').map(str::trim).collect())
}

/// `"name"` as `name`.
fn quoted(s: &str) -> Option<&str> {
    let inner = s.strip_prefix('"')?.strip_suffix('"')?;
    (!inner.is_empty() && !inner.contains('"')).then_some(inner)
}

fn is_word(s: &str) -> bool {
    !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
}

/// A site's line: `HOS_SITE(ident, "name")` or `HOS_SITE_ENGINE(ident, "name", ...)`: its identifier, its name, and
/// whether the engine's.
fn site_line(line: &str) -> Option<(&str, &str, bool)> {
    let (a, engine) = match call(line, "HOS_SITE_ENGINE") {
        Some(a) => (a, true),
        None => (call(line, "HOS_SITE")?, false),
    };
    let [ident, name, ..] = a[..] else { return None };
    let name = quoted(name).filter(|_| is_word(ident))?;
    Some((ident, name, engine))
}

impl HostList {
    /// A flag and a slot for each of a built-in mod's definitions (`game/mods/<name>/sites.toml`) that is not a data
    /// rule and has no line of its own, as game-sites' `build.rs` makes them: the mod's folder says the site is the
    /// game's, and the mod puts its handler on it by name at start. A site with a line keeps it.
    pub fn with_mod_sites(&mut self, defs: &[toml::Table]) {
        for d in defs.iter().filter(|d| !d.contains_key("rule")) {
            if let Some(name) = d.get("name").and_then(toml::Value::as_str) {
                self.sites.entry(crate::table::ident(name)).or_insert_with(|| name.to_owned());
            }
        }
    }

    /// Every site's line in `text`, in order (an identifier named twice is twice here): its identifier and its name.
    pub fn site_lines(text: &str) -> Vec<(String, String)> {
        text.lines().filter_map(site_line).map(|(i, n, _)| (i.into(), n.into())).collect()
    }

    /// The list in `text` (the lines that do not start with one of its macros are left out, as its comments).
    pub fn parse(text: &str) -> HostList {
        let mut out = HostList::default();
        for line in text.lines() {
            if let Some((ident, name, engine)) = site_line(line) {
                out.sites.insert(ident.into(), name.into());
                if engine {
                    out.engine.insert(name.into());
                }
            } else if let Some(a) = call(line, "HOS_SITE_OUTCOME")
                && let [ident, name] = &a[..]
                && let Some(name) = quoted(name).filter(|_| is_word(ident))
            {
                out.outcome.insert((*ident).into(), name.into());
            } else if let Some(a) = call(line, "HOS_VALUE")
                && let [ident, name, ctype, symbol] = &a[..]
                && let Some(name) = quoted(name).filter(|_| is_word(ident) && is_word(ctype) && is_word(symbol))
            {
                out.values.insert(
                    name.into(),
                    HostValue { ident: (*ident).into(), ctype: (*ctype).into(), symbol: (*symbol).into() },
                );
            } else if let Some(a) = call(line, "HOS_TABLE")
                && let [ident, name, symbol] = &a[..]
                && let Some(name) = quoted(name).filter(|_| is_word(ident) && is_word(symbol))
            {
                out.values.insert(
                    name.into(),
                    HostValue {
                        ident: (*ident).into(),
                        ctype: crate::table::TABLE_TYPE.into(),
                        symbol: (*symbol).into(),
                    },
                );
            }
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_each_kind_of_line() {
        let list = HostList::parse(
            "/* HOS_SITE(a_b, \"a.b\") in a comment */\n\
             HOS_SITE(test_step, \"test.step\")\n\
             HOS_SITE_ENGINE(test_engine, \"test.engine\", fn)\n\
             HOS_VALUE(frame_seconds, \"frame.seconds\", uint32_t, hos_frame_seconds_bits)\n\
             HOS_SITE_OUTCOME(test_engine, \"test.engine\")\n\
             HOS_TABLE(rules_life, \"rules.life\", hos_rules_life_table)\n",
        );
        assert_eq!(list.sites.len(), 2);
        assert_eq!(list.outcome, [("test_engine".to_string(), "test.engine".to_string())].into());
        assert_eq!(list.sites["test_step"], "test.step");
        assert_eq!(list.engine, ["test.engine".to_string()].into());
        let v = &list.values["frame.seconds"];
        assert_eq!(
            (v.ident.as_str(), v.ctype.as_str(), v.symbol.as_str()),
            ("frame_seconds", "uint32_t", "hos_frame_seconds_bits")
        );
        let t = &list.values["rules.life"];
        assert_eq!(
            (t.ident.as_str(), t.ctype.as_str(), t.symbol.as_str()),
            ("rules_life", "table", "hos_rules_life_table")
        );
    }

    #[test]
    fn a_mod_s_site_has_a_slot_without_a_line_and_a_rule_none() {
        let mut list = HostList::parse("HOS_SITE_ENGINE(m_kept, \"m.kept\", fn)\n");
        let defs: Vec<toml::Table> =
            ["name = \"m.step\"", "name = \"m.kept\"", "name = \"m.rule\"\nrule = \"mul_f32\""]
                .iter()
                .map(|t| t.parse().unwrap())
                .collect();
        list.with_mod_sites(&defs);
        assert_eq!(list.sites.get("m_step").map(String::as_str), Some("m.step"));
        assert!(!list.sites.contains_key("m_rule"), "a rule has no slot");
        assert_eq!(list.engine, ["m.kept".to_string()].into(), "a line kept as it is");
        assert_eq!(list.sites.len(), 2);
    }
}
