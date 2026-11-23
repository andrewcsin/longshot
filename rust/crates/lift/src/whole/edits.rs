//! The seam between the lift and the game's edits: the hook sites (host/game/sites.toml, placed by the `sites` crate),
//! the host's entry hooks (`ENTRY_HOOK_SYM`) and the text patches' functions (nx2/oot_patches.py's addresses).
//!
//! The edits become mid IR edits in their own crate (`edits::apply(f, &FunctionEdits)`), written beside this one.
//! Until it lands, a function an edit touches is *held*: [`Edits::apply`] says so, the lift leaves it out of the
//! units and lists it (`gen/held.txt`), and the lift is incomplete (its outcome says how many are held). The
//! integration replaces the body of [`Edits::apply`] with the call of the edits crate, and nothing else here.

use plan::Plan;
use std::collections::{BTreeMap, BTreeSet};

/// Why a function is held for the edits crate.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Held(pub String);

/// The edits of a lift, by function.
#[derive(Clone, Debug, Default)]
pub struct Edits {
    /// The functions an edit touches, and the first edit's kind (`site_after`, `entry_hook`, `text_patch` ...).
    touched: BTreeMap<u64, String>,
    /// What each touched function's edits are, written out (its key holds them).
    prints: BTreeMap<u64, String>,
    /// The placed sites (for the edits crate).
    pub placement: Option<sites::Placement>,
}

/// The entries of the functions holding the instruction at `pc` (shared tails: several).
fn holders(plan: &Plan, pcs: &BTreeSet<u64>) -> BTreeMap<u64, Vec<u64>> {
    let mut out: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
    if pcs.is_empty() {
        return out;
    }
    for (&e, f) in &plan.functions {
        for r in &f.runs {
            for &pc in pcs.range(r.clone()) {
                out.entry(pc).or_default().push(e);
            }
        }
    }
    out
}

impl Edits {
    /// The edits of this lift: the placement's sites, the entry hooks' functions (`entry_hooks`: their entries) and the
    /// functions holding an address the text patches name (`patched`).
    pub fn new(
        plan: &Plan,
        placement: Option<sites::Placement>,
        entry_hooks: &BTreeSet<u64>,
        patched: &BTreeSet<u64>,
    ) -> Edits {
        let mut touched = BTreeMap::new();
        let mut prints: BTreeMap<u64, String> = BTreeMap::new();
        let mut inside: Vec<(u64, String, String)> = Vec::new();
        let mut print = |e: u64, what: &str| prints.entry(e).or_default().push_str(&format!("{what}\n"));
        if let Some(p) = &placement {
            for s in &p.sites {
                let r = s.record();
                let what = format!("site {} {} {} {:x} {:?}", r.name, r.ident, r.form, r.pc, r.fields);
                if r.form == "entry" || r.form == "return" {
                    touched.entry(r.entry).or_insert_with(|| format!("site_{}", r.form));
                    print(r.entry, &what);
                } else {
                    inside.push((r.pc, format!("site_{}", r.form), what));
                }
            }
        }
        for &e in entry_hooks {
            touched.entry(e).or_insert_with(|| "entry_hook".to_string());
            print(e, "entry_hook");
        }
        // (a patch's address: the function it starts, or the one whose instruction it is, else every holder)
        for &a in patched {
            match plan.functions.range(..=a).next_back() {
                Some((&e, f)) if e == a || f.contains(a) => {
                    touched.entry(e).or_insert_with(|| "text_patch".to_string());
                    print(e, &format!("text_patch {a:x}"));
                }
                _ => inside.push((a, "text_patch".into(), format!("text_patch {a:x}"))),
            }
        }
        let pcs: BTreeSet<u64> = inside.iter().map(|(pc, ..)| *pc).collect();
        let held_by = holders(plan, &pcs);
        for (pc, why, what) in inside {
            for &e in held_by.get(&pc).into_iter().flatten() {
                touched.entry(e).or_insert_with(|| why.clone());
                print(e, &what);
            }
        }
        // (the placement's labels and kept state for a function are its edits too)
        if let Some(p) = &placement {
            for (e, labels) in &p.labels {
                print(*e, &format!("labels {labels:x?}"));
            }
            for e in p.keep_flags.iter().chain(&p.keep_context) {
                print(*e, "keeps");
            }
        }
        Edits { touched, prints, placement }
    }

    /// The functions an edit touches, and why.
    pub fn touched(&self) -> &BTreeMap<u64, String> {
        &self.touched
    }

    /// `f`'s edits made (the function at `entry`, as lifted): the one call the integration switches to the edits
    /// crate. For now an edited function is [`Held`].
    pub fn apply(&self, entry: u64, f: &mut mir::Function) -> Result<(), Held> {
        let _ = f;
        match self.touched.get(&entry) {
            Some(why) => Err(Held(why.clone())),
            None => Ok(()),
        }
    }

    /// What of the edits changes the function at `entry`'s code, for its key (empty: none). The integration makes it
    /// the edits crate's `FunctionEdits` for the function, hashed.
    pub fn fingerprint(&self, entry: u64) -> &str {
        self.prints.get(&entry).map_or("", String::as_str)
    }
}
