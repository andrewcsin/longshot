//! The mods' ExeFS patches against the game's hook sites: a patch file that would stop one resolving is refused,
//! naming the site (docs/dev/reference/hooks.md). Here, over game-files' patches and the sites' tables, so neither of
//! those crates depends on the other.

use build_core::{Error, Result};
use game_files::nso::Nso;
use game_files::patches::{Kind, PatchFile};
use std::collections::BTreeMap;

/// A site placed in main's shipped code: the site, its code site, its signature's word index (none for a site in
/// another's function), its function's entry (word index), and the words it needs ([`needs`]).
type Placed<'a> = (&'a sites::Site, &'a sites::CodeSite, Option<usize>, i64, BTreeMap<i64, Need>);

/// How a word a site needs may change.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Need {
    /// Not at all.
    Exact,
    /// Only in the bits its signature word ignores.
    Masked(sites::MaskedWord),
}

/// The words a site needs, by word index: its signature's and its guards' as their words read them (a change to a
/// bit a signature word ignores, such as a call's target where it takes any call, leaves the site found), the word it
/// is hooked at, and a jump's target. A site placed before an instruction (`before`, `jump`) does not read that
/// instruction: there, the word its signature covers needs only what the signature reads. Any other form at an
/// instruction (it replaces it, narrows its branch or runs after its call) needs it as it is. `entry`: its function's
/// entry, a word index; `at`: its signature's first word, when found by one.
fn needs(c: &sites::CodeSite, at: Option<usize>, entry: i64) -> BTreeMap<i64, Need> {
    let mut out = BTreeMap::new();
    let mut masked = |start: i64, sig: &sites::Signature| {
        for (j, m) in sig.words().iter().enumerate() {
            out.insert(start + j as i64, Need::Masked(*m));
        }
    };
    if let (Some(at), Some(sig)) = (at, &c.signature) {
        masked(at as i64, sig);
    }
    for g in &c.guards {
        masked(entry + (g.offset / 4) as i64, &g.signature);
    }
    if let Some(off) = c.offset {
        let k = entry + if c.form.at_offset() { (off / 4) as i64 } else { 0 };
        let before = matches!(c.form, sites::Form::Before | sites::Form::Jump);
        if !before || !out.contains_key(&k) {
            out.insert(k, Need::Exact);
        }
    }
    if c.form == sites::Form::Jump
        && let Some(to) = c.to
    {
        out.insert(entry + (to / 4) as i64, Need::Exact);
    }
    out
}

/// The first word of `need` that `new` (the changed words, by word index) changes as the site cannot have it.
fn stopped(need: &BTreeMap<i64, Need>, new: &BTreeMap<i64, u32>) -> Option<i64> {
    need.iter()
        .find(|&(k, n)| {
            new.get(k).is_some_and(|&w| match n {
                Need::Exact => true,
                Need::Masked(m) => !m.matches(w),
            })
        })
        .map(|(&k, _)| k)
}

/// A code or data file that changes the code a hook site is found by or hooked at, or makes its signature match a
/// second place, is refused, its note naming the site: the site is the engine's, and without this the lift would stop.
/// Each file is checked on its own against main as it ships. Returns the refused files' indexes.
pub fn refuse(main: &Nso, tables: &sites::Tables, files: &mut [PatchFile]) -> Result<Vec<usize>> {
    let host = tables.host().map_err(|e| Error::format("hooks", e.to_string()))?;
    let Some(loaded) =
        sites::load(tables, &main.build_id, host.as_ref()).map_err(|e| Error::format("hooks", e.to_string()))?
    else {
        return Ok(Vec::new());
    };
    let sites = loaded.sites;
    let text_end = (main.segments[0].offset + main.segments[0].size) as usize;
    let words: Vec<u32> = main.image[..text_end.min(main.image.len())]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|c| u32::from_le_bytes(*c))
        .collect();
    let n = words.len();
    let code: Vec<(&sites::Site, &sites::CodeSite)> = sites.iter().filter_map(|s| s.code().map(|c| (s, c))).collect();
    // (site, signature at (word index), entry, the words it needs as they are)
    let mut placed: Vec<Placed> = Vec::new();
    let mut entries = BTreeMap::new();
    for &(s, c) in &code {
        let Some(sig) = &c.signature else { continue };
        let hits = sig.find(&words, 0, 2);
        if hits.len() == 1 {
            let at = (hits[0] / 4) as usize;
            let entry = at as i64 - c.signature_offset / 4;
            entries.insert(s.name.clone(), entry);
            placed.push((s, c, Some(at), entry, needs(c, Some(at), entry)));
        }
    }
    for &(s, c) in &code {
        if let Some(inside) = &c.inside
            && let Some(&e) = entries.get(inside)
        {
            placed.push((s, c, None, e, needs(c, None, e)));
        }
    }
    let mut refused = std::collections::BTreeSet::new();
    for (i, f) in files.iter_mut().enumerate() {
        if !f.kind.applies() {
            continue;
        }
        let mut new: BTreeMap<i64, u32> = BTreeMap::new();
        for &(off, byte) in &f.writes {
            let k = off as usize;
            if k < 4 * n {
                let w = new.get(&((k / 4) as i64)).copied().unwrap_or(words[k / 4]);
                let shift = 8 * (k % 4);
                new.insert((k / 4) as i64, (w & !(0xff << shift)) | (u32::from(byte) << shift));
            }
        }
        new.retain(|&k, w| *w != words[k as usize]);
        if new.is_empty() {
            continue;
        }
        let word_at = |t: usize| new.get(&(t as i64)).copied().unwrap_or(words[t]);
        let mut why = None;
        for (s, c, at, e, need) in &placed {
            if let Some(hit) = stopped(need, &new) {
                why = Some(format!(
                    "it changes f_{:x}+{:#x}, the code the site is found by or hooked at: it would stop the game's hook site {} \
                     (docs/dev/reference/hooks.md)",
                    c.function,
                    4 * (hit - e),
                    s.name
                ));
                break;
            }
            let (Some(at), Some(sig)) = (at, &c.signature) else { continue };
            let starts: std::collections::BTreeSet<i64> =
                new.keys().flat_map(|&k| (0..sig.len() as i64).map(move |j| k - j)).collect();
            let second = starts.iter().any(|&t| {
                t >= 0
                    && t as usize != *at
                    && t as usize + sig.len() <= n
                    && sig.words().iter().enumerate().all(|(j, m)| m.matches(word_at(t as usize + j)))
            });
            if second {
                why = Some(format!(
                    "it makes the site's signature match a second place, so the site cannot be found: it would stop the game's \
                     hook site {} (docs/dev/reference/hooks.md)",
                    s.name
                ));
                break;
            }
        }
        if let Some(note) = why {
            f.kind = Kind::Refused;
            f.note = note;
            refused.insert(i);
        }
    }
    Ok(refused.into_iter().collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn site(form: sites::Form, offset: u64, to: Option<u64>) -> sites::CodeSite {
        sites::CodeSite {
            function: 0x833e98f0,
            form,
            offset: Some(offset),
            point: None,
            to,
            can_return: false,
            rule: None,
            wrapper: None,
            // (items.shortcutConfirm's: four moves, any call, a load)
            signature: Some(
                sites::Signature::parse("52800023 52800024 2a1903e2 aa1503e1 94000000/fc000000 f9403668").unwrap(),
            ),
            signature_offset: 0x1b4,
            inside: None,
            fingerprint: None,
            guards: Vec::new(),
        }
    }

    /// A mod that points a call to its own code where a site placed before that call takes any call (Super Hero
    /// Boost's quick select at items.shortcutConfirm's `bl`): the site is still found and still runs before the
    /// call, so the patch is not refused. A change to a bit the signature reads, to a jump's target, or to the call a
    /// site replaces or runs after is.
    #[test]
    fn a_call_retargeted_where_the_site_takes_any_call_is_no_clash() {
        // (the signature at word 0x6d, the entry at word 0x6d - 0x1b4/4, the call at entry + 0x1c4/4 = word 0x71)
        let (at, entry) = (0x6d_usize, 0x6d_i64 - 0x1b4 / 4);
        let call = entry + 0x1c4 / 4;
        let changed = |k: i64, w: u32| BTreeMap::from([(k, w)]);
        let jump = needs(&site(sites::Form::Jump, 0x1c4, Some(0x1c8)), Some(at), entry);
        assert_eq!(stopped(&jump, &changed(call, 0x94612345)), None, "another call at the jump site's call");
        assert_eq!(stopped(&jump, &changed(call, 0x14612345)), Some(call), "a branch where the signature has a call");
        assert_eq!(stopped(&jump, &changed(call - 1, 0xaa1603e1)), Some(call - 1), "a word the signature reads");
        assert_eq!(stopped(&jump, &changed(entry + 0x1c8 / 4, 0x94612345)), Some(entry + 0x72), "the jump's target");
        let before = needs(&site(sites::Form::Before, 0x1c4, None), Some(at), entry);
        assert_eq!(stopped(&before, &changed(call, 0x94612345)), None, "before the call");
        for form in [sites::Form::Replace, sites::Form::After] {
            let n = needs(&site(form, 0x1c4, None), Some(at), entry);
            assert_eq!(stopped(&n, &changed(call, 0x94612345)), Some(call), "{form:?}: the call itself");
        }
    }
}
