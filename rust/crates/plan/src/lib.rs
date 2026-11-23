//! The lift plan: what a discovery decided about the game's code. The old lifter writes one (nx2/lift_plan.py, its
//! format in that file's docstring); the new lifter's discovery makes the same [`Plan`], and [`compare`] says where two
//! plans differ.
//!
//! A function is an entry and every instruction reachable from it without crossing another entry (a64-kit's model):
//! its instructions are kept as runs of consecutive addresses, its labels are the branch targets inside it.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use std::ops::Range;
use std::path::{Path, PathBuf};

/// The format this crate reads and writes.
pub const FORMAT: u32 = 1;

/// What can go wrong reading a plan.
#[derive(Debug, thiserror::Error)]
pub enum Error {
    /// The file could not be read.
    #[error("{path}: {source}")]
    Io {
        /// The file.
        path: PathBuf,
        /// Why.
        source: std::io::Error,
    },
    /// A line is not a record of the format.
    #[error("{path}:{line}: {what}")]
    Parse {
        /// The file.
        path: PathBuf,
        /// The line's number, from 1.
        line: usize,
        /// What is wrong with it.
        what: String,
    },
}

/// One function: its instructions and its labels.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Function {
    /// Its instructions, as runs of consecutive addresses, in address order.
    pub runs: Vec<Range<u64>>,
    /// The addresses branches inside it go to.
    pub labels: BTreeSet<u64>,
}

impl Function {
    /// Its instructions' addresses, in order.
    pub fn pcs(&self) -> impl Iterator<Item = u64> + '_ {
        self.runs.iter().flat_map(|r| r.clone().step_by(4))
    }

    /// How many instructions it has.
    pub fn len(&self) -> usize {
        self.runs.iter().map(|r| ((r.end - r.start) / 4) as usize).sum()
    }

    /// Whether it has none.
    pub fn is_empty(&self) -> bool {
        self.runs.is_empty()
    }

    /// Whether the instruction at `pc` is one of its own.
    pub fn contains(&self, pc: u64) -> bool {
        let i = self.runs.partition_point(|r| r.end <= pc);
        self.runs.get(i).is_some_and(|r| r.contains(&pc))
    }

    /// A function of these instructions (any order, no repeats needed) and labels.
    pub fn from_pcs(pcs: impl IntoIterator<Item = u64>, labels: BTreeSet<u64>) -> Function {
        let mut sorted: Vec<u64> = pcs.into_iter().collect();
        sorted.sort_unstable();
        sorted.dedup();
        let mut runs: Vec<Range<u64>> = Vec::new();
        for pc in sorted {
            match runs.last_mut() {
                Some(r) if r.end == pc => r.end = pc + 4,
                _ => runs.push(pc..pc + 4),
            }
        }
        Function { runs, labels }
    }
}

/// A PLT stub: the function it jumps to, and the GOT slot it reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Plt {
    /// The function the stub's GOT slot holds.
    pub target: u64,
    /// The slot's address.
    pub slot: u64,
}

/// A hook site as the old lifter placed it (nx2/hooks.py), kept for comparison with the new lifter's own resolver.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SiteRecord {
    /// Its name in the table (`text.letterStep`).
    pub name: String,
    /// Its C identifier (`text_letterStep`).
    pub ident: String,
    /// Its form: entry, return, after, before, replace, branch, allow or jump.
    pub form: String,
    /// The function it is in.
    pub entry: u64,
    /// The instruction it is at (the entry, for the entry and return forms).
    pub pc: u64,
    /// Its other keys (args, can_return, to, rule, value, callee), as written.
    pub fields: BTreeMap<String, String>,
}

/// A whole plan.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Plan {
    /// The image's memory file.
    pub image: PathBuf,
    /// The image's base address.
    pub base: u64,
    /// The code ranges.
    pub code: Vec<Range<u64>>,
    /// Every entry: an address control may come in at, which starts a function of its own.
    pub entries: BTreeSet<u64>,
    /// The host's functions at guest addresses, by C name.
    pub hooks: BTreeMap<u64, String>,
    /// The functions, by entry.
    pub functions: BTreeMap<u64, Function>,
    /// The recovered jump tables: a BR's address and the targets it may go to.
    pub jump_tables: BTreeMap<u64, Vec<u64>>,
    /// The PLT stubs, by entry.
    pub plt: BTreeMap<u64, Plt>,
    /// The functions that call `__setjmp`, with their calls' return addresses.
    pub setjmp_owners: BTreeMap<u64, Vec<u64>>,
    /// BLRs called directly when they go to their usual target.
    pub devirt: BTreeMap<u64, u64>,
    /// The placed hook sites.
    pub sites: Vec<SiteRecord>,
}

impl Plan {
    /// A call's target followed through PLT stubs (at most four deep) to the function it calls.
    pub fn callee(&self, mut t: u64) -> u64 {
        for _ in 0..4 {
            match self.plt.get(&t) {
                Some(stub) => t = stub.target,
                None => break,
            }
        }
        t
    }

    /// The functions the instruction at `pc` is lifted in (its own, and any whose body runs into it), by entry.
    pub fn holders(&self, pc: u64) -> Vec<u64> {
        self.functions.iter().filter(|(_, f)| f.contains(pc)).map(|(&e, _)| e).collect()
    }

    /// The plan in the file at `path`.
    pub fn load(path: &Path) -> Result<Plan, Error> {
        let text = std::fs::read_to_string(path).map_err(|source| Error::Io { path: path.into(), source })?;
        Plan::parse(&text).map_err(|(line, what)| Error::Parse { path: path.into(), line, what })
    }

    /// The plan in `text`, or the line (from 1) where it stops being one and why.
    pub fn parse(text: &str) -> Result<Plan, (usize, String)> {
        let mut plan = Plan::default();
        let mut lines = text.lines().enumerate();
        match lines.next() {
            Some((_, head)) if head == format!("longshot-lift-plan {FORMAT}") => {}
            _ => return Err((1, format!("not a lift plan of format {FORMAT}"))),
        }
        for (i, line) in lines {
            plan.record(line).map_err(|what| (i + 1, what))?;
        }
        Ok(plan)
    }

    fn record(&mut self, line: &str) -> Result<(), String> {
        let mut f = line.split(' ');
        let kind = f.next().unwrap_or("");
        let mut next = |what: &str| f.next().ok_or_else(|| format!("{kind}: no {what}"));
        match kind {
            "image" => {
                self.image = PathBuf::from(next("path")?);
                self.base = hex(next("base")?)?;
            }
            "code" => {
                let lo = hex(next("start")?)?;
                self.code.push(lo..hex(next("end")?)?);
            }
            "entry" => {
                self.entries.insert(hex(next("address")?)?);
            }
            "hook" => {
                let addr = hex(next("address")?)?;
                self.hooks.insert(addr, next("name")?.to_string());
            }
            "func" => {
                let entry = hex(next("entry")?)?;
                let mut func = Function { runs: ranges(next("runs")?)?, labels: BTreeSet::new() };
                if let Ok(word) = next("labels") {
                    if word != "labels" {
                        return Err(format!("func {entry:x}: {word:?} where labels go"));
                    }
                    func.labels = list(next("label list")?)?.into_iter().collect();
                }
                self.functions.insert(entry, func);
            }
            "jt" => {
                let pc = hex(next("br")?)?;
                self.jump_tables.insert(pc, list(next("targets")?)?);
            }
            "plt" => {
                let stub = hex(next("stub")?)?;
                let target = hex(next("target")?)?;
                self.plt.insert(stub, Plt { target, slot: hex(next("slot")?)? });
            }
            "setjmp" => {
                let owner = hex(next("owner")?)?;
                self.setjmp_owners.insert(owner, list(next("returns")?)?);
            }
            "devirt" => {
                let pc = hex(next("blr")?)?;
                self.devirt.insert(pc, hex(next("target")?)?);
            }
            // (an old checkout's plan names the functions its old lifter kept to its own C: nothing here reads them)
            "old" => {}
            "site" => {
                let name = next("name")?.to_string();
                let ident = next("ident")?.to_string();
                let form = next("form")?.to_string();
                let entry = hex(next("entry")?)?;
                let pc = hex(next("pc")?)?;
                let mut fields = BTreeMap::new();
                for kv in f {
                    let (k, v) = kv.split_once('=').ok_or_else(|| format!("site {name}: {kv:?} is not key=value"))?;
                    fields.insert(k.to_string(), v.to_string());
                }
                self.sites.push(SiteRecord { name, ident, form, entry, pc, fields });
            }
            "" => {}
            other => return Err(format!("unknown record {other:?}")),
        }
        Ok(())
    }

    /// The function `pc` belongs to whose entry is at or below it, if `pc` is one of its instructions.
    pub fn function_at(&self, pc: u64) -> Option<(u64, &Function)> {
        let (&e, f) = self.functions.range(..=pc).next_back()?;
        f.contains(pc).then_some((e, f))
    }
}

fn hex(s: &str) -> Result<u64, String> {
    u64::from_str_radix(s, 16).map_err(|_| format!("{s:?} is not a hex number"))
}

fn list(s: &str) -> Result<Vec<u64>, String> {
    s.split(',').map(hex).collect()
}

fn ranges(s: &str) -> Result<Vec<Range<u64>>, String> {
    s.split(',')
        .map(|r| {
            let (lo, hi) = r.split_once('-').ok_or_else(|| format!("{r:?} is not lo-hi"))?;
            Ok(hex(lo)?..hex(hi)?)
        })
        .collect()
}

/// How two plans differ, part by part: what only one has, and what both have but not alike.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Difference {
    /// Entries only the first plan has.
    pub entries_only_a: Vec<u64>,
    /// Entries only the second plan has.
    pub entries_only_b: Vec<u64>,
    /// Functions only the first plan has.
    pub functions_only_a: Vec<u64>,
    /// Functions only the second plan has.
    pub functions_only_b: Vec<u64>,
    /// Functions both have, with other instructions.
    pub bodies_differ: Vec<u64>,
    /// Functions both have, with the same instructions but other labels.
    pub labels_differ: Vec<u64>,
    /// BRs whose jump tables differ (or that only one plan has a table for).
    pub jump_tables_differ: Vec<u64>,
    /// PLT stubs that differ (or only one plan has).
    pub plt_differ: Vec<u64>,
    /// setjmp owners that differ (or only one plan has).
    pub setjmp_differ: Vec<u64>,
}

impl Difference {
    /// Whether the plans are alike in every part compared.
    pub fn is_empty(&self) -> bool {
        *self == Difference::default()
    }
}

fn only<K: Ord + Copy, V>(a: &BTreeMap<K, V>, b: &BTreeMap<K, V>) -> Vec<K> {
    a.keys().filter(|k| !b.contains_key(k)).copied().collect()
}

fn differ<K: Ord + Copy, V: PartialEq>(a: &BTreeMap<K, V>, b: &BTreeMap<K, V>) -> Vec<K> {
    let mut out: Vec<K> = a.iter().filter(|(k, v)| b.get(k) != Some(v)).map(|(k, _)| *k).collect();
    out.extend(only(b, a));
    out.sort();
    out
}

/// Where plans `a` and `b` differ: their entries, functions (instructions and labels), jump tables, PLT stubs and setjmp
/// owners. (The hooks, sites and old-only functions are the Python side's, not discovery's.)
pub fn compare(a: &Plan, b: &Plan) -> Difference {
    let mut d = Difference {
        entries_only_a: a.entries.difference(&b.entries).copied().collect(),
        entries_only_b: b.entries.difference(&a.entries).copied().collect(),
        functions_only_a: only(&a.functions, &b.functions),
        functions_only_b: only(&b.functions, &a.functions),
        jump_tables_differ: differ(&a.jump_tables, &b.jump_tables),
        plt_differ: differ(&a.plt, &b.plt),
        setjmp_differ: differ(&a.setjmp_owners, &b.setjmp_owners),
        ..Difference::default()
    };
    for (e, fa) in &a.functions {
        if let Some(fb) = b.functions.get(e) {
            if fa.runs != fb.runs {
                d.bodies_differ.push(*e);
            } else if fa.labels != fb.labels {
                d.labels_differ.push(*e);
            }
        }
    }
    d
}

impl fmt::Display for Difference {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let parts: [(&str, &Vec<u64>); 9] = [
            ("entries only in the first", &self.entries_only_a),
            ("entries only in the second", &self.entries_only_b),
            ("functions only in the first", &self.functions_only_a),
            ("functions only in the second", &self.functions_only_b),
            ("functions with other instructions", &self.bodies_differ),
            ("functions with other labels", &self.labels_differ),
            ("jump tables that differ", &self.jump_tables_differ),
            ("PLT stubs that differ", &self.plt_differ),
            ("setjmp owners that differ", &self.setjmp_differ),
        ];
        for (what, list) in parts {
            if list.is_empty() {
                continue;
            }
            write!(f, "{}: {what}", list.len())?;
            for a in list.iter().take(8) {
                write!(f, " {a:#x}")?;
            }
            writeln!(f, "{}", if list.len() > 8 { " ..." } else { "" })?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const TEXT: &str = "longshot-lift-plan 1
image /w/image.bin 80000000
code 80000000 80001000
entry 80000000
entry 80000100
hook 80000200 imp_memcpy
func 80000000 80000000-80000010,80000020-80000028 labels 80000020
func 80000100 80000100-80000104
jt 80000008 80000020,80000024
plt 80000100 80000300 80000f00
setjmp 80000000 80000014
old 80000000 after
site text.letterStep text_letterStep after 80000000 80000004 args=x19:ptr:anim can_return=0
";

    #[test]
    fn parses_every_record() {
        let p = Plan::parse(TEXT).unwrap();
        assert_eq!(p.base, 0x8000_0000);
        assert_eq!(p.code, vec![0x8000_0000..0x8000_1000]);
        assert_eq!(p.entries.len(), 2);
        let f = &p.functions[&0x8000_0000];
        assert_eq!(f.len(), 6);
        assert!(f.contains(0x8000_0024) && !f.contains(0x8000_0010));
        assert_eq!(p.function_at(0x8000_000c).map(|(e, _)| e), Some(0x8000_0000));
        assert_eq!(p.function_at(0x8000_0018), None);
        assert_eq!(p.plt[&0x8000_0100], Plt { target: 0x8000_0300, slot: 0x8000_0f00 });
        assert_eq!(p.sites[0].fields["args"], "x19:ptr:anim");
    }

    #[test]
    fn says_where_a_bad_line_is() {
        assert_eq!(Plan::parse("nope").unwrap_err().0, 1);
        let bad = TEXT.replace("jt 80000008", "jt zz");
        assert_eq!(Plan::parse(&bad).unwrap_err().0, 9);
    }

    #[test]
    fn from_pcs_makes_runs() {
        let f = Function::from_pcs([8, 0, 4, 16, 4], BTreeSet::new());
        assert_eq!(f.runs, vec![0..12, 16..20]);
    }

    #[test]
    fn compare_names_each_part() {
        let a = Plan::parse(TEXT).unwrap();
        assert!(compare(&a, &a).is_empty());
        let mut b = a.clone();
        b.functions.get_mut(&0x8000_0000).unwrap().labels.insert(0x8000_0004);
        b.jump_tables.clear();
        b.entries.insert(0x8000_0400);
        let d = compare(&a, &b);
        assert_eq!(d.labels_differ, vec![0x8000_0000]);
        assert_eq!(d.jump_tables_differ, vec![0x8000_0008]);
        assert_eq!(d.entries_only_b, vec![0x8000_0400]);
        assert!(d.to_string().contains("1: functions with other labels 0x80000000"));
    }
}
