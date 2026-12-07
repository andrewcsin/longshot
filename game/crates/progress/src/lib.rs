//! The Progress catalogue: what there is to do in the game, the save entry that tells whether each thing is done, what
//! it takes, and what the game writes when it is done. Read from a `progress.sav` here (the modtool ops the launcher
//! calls); the `system/progress` mod reads the same file and the live flags in the game.
//!
//! The catalogue names flags and enum values by the game's own names, read as their MurmurHash3 ([`hash`]); a token
//! made only of digits is a number. The save format: header, a table of (hash, value) pairs in 33 sections, the data,
//! then the list of 64-bit keys ended by 0. The game keeps no checksum.

#[cfg(test)]
mod tests;

use std::collections::{HashMap, HashSet};
use std::sync::LazyLock;

const MAGIC: u32 = 0x0102_0304;
const KEYS_ENTRY: u32 = 0xA3DB_7114; // the Bool64bitKey section entry that gives where the 64-bit keys start
const KEYS_SECTION: u32 = 32; // Bool64bitKey, last of the file's 33 sections

/// What went wrong, in words for the player.
#[derive(Debug, thiserror::Error)]
#[error("{0}")]
pub struct Error(String);

/// A result of this crate.
pub type Result<T> = std::result::Result<T, Error>;

fn fail<T>(text: impl Into<String>) -> Result<T> {
    Err(Error(text.into()))
}

/// A name's MurmurHash3 (x86, 32 bits, seed 0): how the game keys its flags and its enum values.
pub fn hash(name: &[u8]) -> u32 {
    const C1: u32 = 0xcc9e_2d51;
    const C2: u32 = 0x1b87_3593;
    let mix = |k: u32| k.wrapping_mul(C1).rotate_left(15).wrapping_mul(C2);
    let mut h = 0u32;
    let (blocks, tail) = name.as_chunks::<4>();
    for b in blocks {
        h ^= mix(u32::from_le_bytes(*b));
        h = h.rotate_left(13).wrapping_mul(5).wrapping_add(0xe654_6b64);
    }
    if !tail.is_empty() {
        h ^= mix(tail.iter().rev().fold(0, |k, &b| (k << 8) | u32::from(b)));
    }
    h ^= name.len() as u32;
    h ^= h >> 16;
    h = h.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 13;
    h = h.wrapping_mul(0xc2b2_ae35);
    h ^ (h >> 16)
}

/// A token of the catalogue: a number, or a name read as its hash.
fn value(token: &str) -> Result<u32> {
    if token.is_empty() {
        return fail("a name or a number was expected");
    }
    if token.bytes().all(|b| b.is_ascii_digit()) {
        return token.parse().or_else(|_| fail(format!("{token} is too large")));
    }
    Ok(hash(token.as_bytes()))
}

/// How the save tells that a line is done.
#[derive(Debug, PartialEq)]
pub enum Test {
    /// Hash, default value: done when true.
    Bool(u32, u32),
    /// Hash, default, final value: done at the last step.
    Enum(u32, u32, u32),
    /// Hash, default, threshold (Gold Skulltula tokens, rupees).
    AtLeast(u32, u32, u32),
    /// Hash, default, values: a quest at one of these steps or later (a mask sold).
    OneOf(u32, u32, Vec<u32>),
    /// Its key, or the key + 2.
    GoldSkulltula(u64),
    /// A placement's 64-bit key.
    Key(u64),
    /// "not TEST": the game's own conditions can ask for something not done.
    Not(Box<Test>),
    /// "A/B": one thing kept in two fields (seen from two maps), either one is enough.
    Any(Vec<Test>),
    /// A test the catalogue cannot write.
    Never,
}

/// One thing to do.
pub struct Item {
    /// The chapter of the story it belongs to (an index of [`Catalogue::chapters`]).
    pub chapter: usize,
    /// Where the catalogue lists it: an area key, "Story" or "SideQuests".
    pub place: String,
    name: [String; 2], // French, English (empty: the French)
    note: [String; 2], // "reward║needs║detail"
    /// The game area it happens in (the place when the catalogue leaves it empty).
    pub area: String,
    /// A key of [`KINDS`].
    pub kind: String,
    /// How the save tells that it is done.
    pub test: Test,
    /// What it takes: paths (one is enough), each a list of requirements (all needed), each a choice of tests.
    needs: Vec<Vec<Vec<Test>>>,
    /// What the game writes when it is done (column 11, see [`complete`]).
    effects: String,
    /// What it gives: an index of [`REWARDS`] (column 12; the last one when the catalogue leaves it empty or unknown).
    pub reward: usize,
}

/// The whole catalogue.
pub struct Catalogue {
    /// The story's chapters, in order: (French, English).
    pub chapters: Vec<[String; 2]>,
    /// The areas' names by key: (French, English).
    pub places: HashMap<String, [String; 2]>,
    /// The totals the game counts to (`#stat` lines).
    pub stats: HashMap<String, u32>,
    /// The things to do, in the catalogue's order.
    pub items: Vec<Item>,
}

fn pick(texts: &[String; 2], english: bool) -> &str {
    if english && !texts[1].is_empty() { &texts[1] } else { &texts[0] }
}

impl Item {
    /// Its name, in English or French.
    pub fn name(&self, english: bool) -> &str {
        pick(&self.name, english)
    }
    /// Its note whole, "reward║needs║detail", in English or French.
    pub fn note(&self, english: bool) -> &str {
        pick(&self.note, english)
    }
    /// Reward, needs, detail (a note without ║ is all detail); each may be empty.
    pub fn parts(&self, english: bool) -> [&str; 3] {
        let mut p = pick(&self.note, english).splitn(3, '║');
        match (p.next(), p.next(), p.next()) {
            (Some(r), Some(c), Some(d)) => [r, c, d],
            (Some(d), _, _) => ["", "", d],
            _ => ["", "", ""],
        }
    }
    /// Done in this save.
    pub fn done(&self, s: &Save) -> bool {
        check(&self.test, s)
    }
    /// Feasible now: one of the paths whose every requirement the save meets (nothing to check: feasible).
    pub fn feasible(&self, s: &Save) -> bool {
        self.needs.is_empty() || self.needs.iter().any(|path| path.iter().all(|need| need.iter().any(|t| check(t, s))))
    }
    /// Whether marking it done is known (the catalogue says what the game writes for it).
    pub fn can_mark(&self) -> bool {
        !self.effects.is_empty()
    }
}

/// The kinds of lines, in the order an area shows them: (catalogue key, label in English).
pub const KINDS: &[(&str, &str)] = &[
    ("story", "Story"),
    ("quest", "Side quests"),
    ("minigame", "Minigames"),
    ("trade", "Trades"),
    ("chest", "Chests"),
    ("heart", "Pieces of Heart"),
    ("fairy", "Great Fairies"),
    ("bean", "Magic beans"),
    ("poe", "Big Poes"),
    ("skulltula", "Gold Skulltulas"),
];

/// The kinds of reward the list can be filtered by: (catalogue key, label in English). The last one takes what no
/// other fits.
pub const REWARDS: &[(&str, &str)] = &[
    ("item", "One-off items"),
    ("heart", "Pieces of Heart and containers"),
    ("skulltula", "Gold Skulltulas"),
    ("fairy", "Great Fairy gifts"),
    ("rupees", "Rupees"),
    ("dungeon", "Keys and dungeon items"),
    ("upgrade", "Ammo and upgrades"),
    ("other", "Everything else"),
];

/// The game's areas in the order the story reaches them (the game's own area keys; one unknown goes last).
pub const AREA_ORDER: &[&str] = &[
    "KokiriForest",
    "InsideTheDekuTree",
    "LostWood",
    "SacredForestMeadow",
    "HyruleField",
    "LonLonRanch",
    "Market",
    "HyruleCastle",
    "KakarikoVillage",
    "Graveyard",
    "DeathMountainTrail",
    "GoronCity",
    "DodongoCavern",
    "DeathMountainCrater",
    "ZoraRiver",
    "ZoraDomain",
    "ZoraFountain",
    "InsideJabuJabuBelly",
    "LakeHylia",
    "TimeTemple",
    "ForestTemple",
    "BossRush",
    "FireTemple",
    "IceCavern",
    "WaterTemple",
    "BottomOfTheWell",
    "ShadowTemple",
    "GerudoValley",
    "GerudoFortress",
    "GerudoTrainingGround",
    "HountedWasteland",
    "DesertColossus",
    "SpiritTemple",
    "GanonCastle",
    "InsideGanonCastle",
];

impl Catalogue {
    /// Reads a catalogue: "#chapter", "#place" and "#stat" lines, then one line per thing to do (chapter, place,
    /// name, note, test, needs, English name, English note, area, kind, effects, reward).
    pub fn read(text: &str) -> Result<Catalogue> {
        let mut c = Catalogue { chapters: vec![], places: HashMap::new(), stats: HashMap::new(), items: vec![] };
        for (n, line) in text.lines().enumerate() {
            let col: Vec<&str> = line.split('\t').collect();
            let field = |i: usize| col.get(i).copied().unwrap_or("").to_string();
            let at = |e: Error| Error(format!("catalogue line {}: {e}", n + 1));
            match col[0] {
                "" => {}
                "#chapter" => c.chapters.push([field(2), field(3)]),
                "#place" => {
                    c.places.insert(field(1), [field(2), field(3)]);
                }
                "#stat" => {
                    c.stats.insert(field(1), number(col.get(2)).map_err(at)?);
                }
                _ => {
                    if col.len() < 5 {
                        return Err(at(Error("5 columns expected".into())));
                    }
                    // 6th column: "path|path", path = "requirement;requirement", requirement = "test/test"
                    let mut needs = vec![];
                    for path in col.get(5).unwrap_or(&"").split('|').filter(|s| !s.is_empty()) {
                        let mut all = vec![];
                        for need in path.split(';') {
                            all.push(need.split('/').map(read_test).collect::<Result<Vec<_>>>().map_err(at)?);
                        }
                        needs.push(all);
                    }
                    c.items.push(Item {
                        chapter: number(col.first()).map_err(at)?,
                        place: field(1),
                        name: [field(2), field(6)],
                        note: [field(3), field(7)],
                        area: col.get(8).filter(|a| !a.is_empty()).unwrap_or(&col[1]).to_string(),
                        kind: col.get(9).filter(|k| !k.is_empty()).unwrap_or(&"chest").to_string(),
                        test: read_test(col[4]).map_err(at)?,
                        needs,
                        effects: field(10),
                        reward: REWARDS.iter().position(|r| r.0 == field(11)).unwrap_or(REWARDS.len() - 1),
                    });
                }
            }
        }
        if c.items.is_empty() || c.chapters.is_empty() {
            return fail("empty catalogue");
        }
        Ok(c)
    }

    /// A place's name from the catalogue; "Story" and "Side quests", which are no places, in English.
    pub fn place(&self, key: &str, english: bool) -> String {
        match key {
            "Story" => "Story".into(),
            "SideQuests" => "Side quests".into(),
            _ => self.places.get(key).map_or(key, |p| pick(p, english)).into(),
        }
    }
}

/// The catalogue Longshot ships, the one file the `system/progress` mod reads too.
pub static CATALOGUE: LazyLock<std::result::Result<Catalogue, String>> = LazyLock::new(|| {
    Catalogue::read(include_str!("../../../mods/progress/data/catalogue.tsv")).map_err(|e| e.to_string())
});

fn number<T: std::str::FromStr>(t: Option<&&str>) -> Result<T> {
    t.and_then(|s| s.parse().ok()).ok_or_else(|| Error(format!("a number was expected: {t:?}")))
}

/// "bool F D", "enum F D END", "min F D N", "oneof F D V…", "gs ID", "key ID", "not TEST", "TEST/TEST" (either);
/// anything else is never done. F, D, END and V are names or numbers.
fn read_test(text: &str) -> Result<Test> {
    if let Some(rest) = text.strip_prefix("not ") {
        return Ok(Test::Not(Box::new(read_test(rest)?)));
    }
    if text.contains('/') {
        return Ok(Test::Any(text.split('/').map(read_test).collect::<Result<_>>()?));
    }
    let t: Vec<&str> = text.split(' ').collect();
    let v = |i: usize| value(t.get(i).copied().unwrap_or(""));
    Ok(match t[0] {
        "bool" => Test::Bool(v(1)?, v(2)?),
        "enum" => Test::Enum(v(1)?, v(2)?, v(3)?),
        "min" => Test::AtLeast(v(1)?, v(2)?, v(3)?),
        "gs" => Test::GoldSkulltula(number(t.get(1))?),
        "key" => Test::Key(number(t.get(1))?),
        "oneof" => Test::OneOf(v(1)?, v(2)?, t.iter().skip(3).map(|x| value(x)).collect::<Result<_>>()?),
        _ => Test::Never,
    })
}

/// What a progress.sav holds: the table's values by hash, and the 64-bit keys that are set.
pub struct Save {
    /// The table's values by hash (an enum's value is the hash of its name).
    pub values: HashMap<u32, u32>,
    /// The placements' 64-bit keys that are set.
    pub keys: HashSet<u64>,
}

fn word(d: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(d.get(o..o + 4)?.try_into().ok()?))
}

/// The table's pairs: (offset of the pair, section, hash, value), section starts left out.
fn pairs(d: &[u8]) -> impl Iterator<Item = (usize, u32, u32, u32)> + '_ {
    let end = (word(d, 8).unwrap_or(0) as usize).min(d.len());
    let mut section = u32::MAX;
    (0x20..end.saturating_sub(7)).step_by(8).filter_map(move |o| {
        let (h, v) = (word(d, o)?, word(d, o + 4)?);
        if h == 0 {
            section = v;
            return None;
        }
        Some((o, section, h, v))
    })
}

/// Where the 64-bit key list starts: after the table (a damaged file pointing inside it is not read), within the file.
fn keys_start(d: &[u8]) -> Option<usize> {
    let table_end = word(d, 8)? as usize;
    pairs(d)
        .find(|&(_, s, h, _)| s == KEYS_SECTION && h == KEYS_ENTRY)
        .map(|(_, _, _, v)| v as usize)
        .filter(|&p| p >= table_end && p > 0 && p <= d.len())
}

/// The keys from `start`, and where the list ends (after its 0); None for a list cut short (a file being written).
fn key_list(d: &[u8], start: usize) -> Option<(Vec<u64>, usize)> {
    let (mut keys, mut p) = (vec![], start);
    loop {
        let k = u64::from_le_bytes(d.get(p..p + 8)?.try_into().ok()?);
        p += 8;
        if k == 0 {
            return Some((keys, p));
        }
        keys.push(k);
    }
}

impl Save {
    /// None for a file in another format, or still being written.
    pub fn read(d: &[u8]) -> Option<Save> {
        if word(d, 0)? != MAGIC || word(d, 8)? as usize > d.len() {
            return None;
        }
        // (the first pair of a hash, as the game reads it and as `complete` writes it)
        let mut values = HashMap::new();
        for p in pairs(d).filter(|p| p.1 != KEYS_SECTION) {
            values.entry(p.2).or_insert(p.3);
        }
        let (keys, _) = key_list(d, keys_start(d)?)?;
        Some(Save { values, keys: keys.into_iter().collect() })
    }
}

/// A save that holds only `values` (one section) and the 64-bit `keys`, in the game's format: no game data, for the
/// tests of what reads and writes saves.
pub fn blank_save(values: &[(u32, u32)], keys: &[u64]) -> Vec<u8> {
    let mut table = vec![(0, 0)];
    table.extend(values);
    table.extend([(0, KEYS_SECTION), (KEYS_ENTRY, 0)]);
    let end = 0x20 + table.len() * 8;
    let mut d = vec![0u8; 0x20];
    d[..4].copy_from_slice(&MAGIC.to_le_bytes());
    d[8..12].copy_from_slice(&(end as u32).to_le_bytes());
    for (h, v) in table {
        d.extend(h.to_le_bytes());
        d.extend(if h == KEYS_ENTRY { end as u32 } else { v }.to_le_bytes());
    }
    let mut keys = keys.to_vec();
    keys.sort_unstable();
    for k in keys.iter().chain([&0]) {
        d.extend(k.to_le_bytes());
    }
    d
}

/// Whether the save meets a test (a value missing from the save reads as the test's default).
pub fn check(t: &Test, s: &Save) -> bool {
    let value = |h: &u32, d: &u32| *s.values.get(h).unwrap_or(d);
    match t {
        Test::Bool(h, d) => value(h, d) != 0,
        Test::Enum(h, d, f) => value(h, d) == *f,
        Test::AtLeast(h, d, n) => value(h, d) >= *n,
        Test::OneOf(h, d, v) => v.contains(&value(h, d)),
        Test::GoldSkulltula(k) => s.keys.contains(k) || s.keys.contains(&(k + 2)),
        Test::Key(k) => s.keys.contains(k),
        Test::Not(t) => !check(t, s),
        Test::Any(v) => v.iter().any(|t| check(t, s)),
        Test::Never => false,
    }
}

/// The save `d` with line `item` done, as the game itself would have it: its effects (catalogue column 11, worked out
/// from the game's event flows and item table) applied in order. Refused for a line done already (there is no going
/// back) or not feasible yet (the save would hold a state the game cannot reach). The result must read back with the
/// line done, else nothing comes out.
///
/// Effects, ";" between them: `set F V`; `step F V O1,O2…` (a quest step, never backwards in the order O);
/// `from F V O…` (the following ones only if step F was before V at the start); `key K`; `stock S N CAP` (a counter
/// raised by N within CAP, or lowered for a negative N; CAP = `max:M` or `bag:F1=T1,F2=T2…[|base:B]`, the largest bag
/// held); `fill S CAP`; `piece P L M` (a Piece of Heart: four make a heart); `container L M`; `heal L M`;
/// `bottle OK1:ITEM1,… EMPTY FULL` (the first empty bottle filled). Flags and values are names or numbers.
pub fn complete(d: &[u8], item: &Item) -> Result<Vec<u8>> {
    let Some(s) = Save::read(d) else { return fail("the save cannot be read") };
    if item.done(&s) {
        return fail("this line is done already");
    }
    if !item.feasible(&s) {
        return fail("this line is not feasible yet in this save");
    }
    if !item.can_mark() {
        return fail("what this line gives is not known");
    }
    let Some(start) = keys_start(d) else { return fail("the key list is missing") };
    let Some((mut keys, end)) = key_list(d, start) else { return fail("the key list is cut short") };
    // (the list grows by 8 bytes a key: whatever followed it would move, and a table offset pointing there would be wrong)
    if end != d.len() {
        return fail("the save has data after the key list");
    }
    // where each value sits in the table; the first pair of a hash wins, as the game reads it
    let mut place: HashMap<u32, usize> = HashMap::new();
    for (o, sec, h, _) in pairs(d) {
        if sec != KEYS_SECTION {
            place.entry(h).or_insert(o + 4);
        }
    }
    let mut out = d[..start].to_vec();
    let get = |out: &[u8], h: u32| place.get(&h).and_then(|&o| word(out, o)).unwrap_or(0);
    let set = |out: &mut Vec<u8>, h: u32, v: u32| -> Result<()> {
        let Some(&o) = place.get(&h) else { return fail(format!("the save has no value {h}")) };
        out[o..o + 4].copy_from_slice(&v.to_le_bytes());
        Ok(())
    };
    let cap = |out: &[u8], spec: &str| -> Result<u32> {
        if let Some(m) = spec.strip_prefix("max:") {
            return value(m);
        }
        let Some(spec) = spec.strip_prefix("bag:") else { return fail(format!("bad cap {spec}")) };
        let (bags, base) = spec.split_once("|base:").unwrap_or((spec, "0"));
        let mut best = None;
        for b in bags.split(',').filter(|b| !b.is_empty()) {
            let Some((h, size)) = b.split_once('=') else { return fail(format!("bad bag {b}")) };
            if get(out, value(h)?) != 0 {
                best = best.max(Some(value(size)?));
            }
        }
        match best {
            Some(b) => Ok(b),
            None => value(base),
        }
    };
    let arg = |a: &[&str], i: usize| value(a.get(i).copied().unwrap_or(""));
    let order =
        |a: &[&str], i: usize| -> Result<Vec<u32>> { a.get(i).copied().unwrap_or("").split(',').map(value).collect() };
    let rank = |o: &[u32], v: u32| o.iter().position(|x| *x == v);
    let (mut active, mut at_start) = (true, HashMap::new());
    for op in item.effects.split(';').map(str::trim).filter(|o| !o.is_empty()) {
        let a: Vec<&str> = op.split(' ').collect();
        match a[0] {
            "from" => {
                let (h, v, o) = (arg(&a, 1)?, arg(&a, 2)?, order(&a, 3)?);
                let was = *at_start.entry(h).or_insert_with(|| get(&out, h));
                active = match (rank(&o, was), rank(&o, v)) {
                    (Some(w), Some(t)) => w < t,
                    _ => true,
                };
            }
            _ if !active => {}
            "set" => set(&mut out, arg(&a, 1)?, arg(&a, 2)?)?,
            "step" => {
                let (h, v, o) = (arg(&a, 1)?, arg(&a, 2)?, order(&a, 3)?);
                let ahead = match (rank(&o, get(&out, h)), rank(&o, v)) {
                    (Some(w), Some(t)) => w < t,
                    _ => true,
                };
                if ahead {
                    set(&mut out, h, v)?;
                }
            }
            "key" => {
                let k: u64 = number(a.get(1))?;
                if !keys.contains(&k) {
                    keys.push(k);
                }
            }
            "stock" => {
                let h = arg(&a, 1)?;
                let by: i64 = number(a.get(2))?;
                let now = i64::from(get(&out, h));
                let top = i64::from(cap(&out, a.get(3).copied().unwrap_or("max:0"))?);
                let v = if by > 0 { (now + by).min(top.max(now)) } else { (now + by).max(0) };
                set(&mut out, h, v as u32)?;
            }
            "fill" => {
                let v = cap(&out, a.get(2).copied().unwrap_or("max:0"))?;
                set(&mut out, arg(&a, 1)?, v)?;
            }
            "piece" => {
                let (p, l, m) = (arg(&a, 1)?, arg(&a, 2)?, arg(&a, 3)?);
                if get(&out, p).saturating_add(1) >= 4 {
                    let max = get(&out, m).saturating_add(4);
                    set(&mut out, p, 0)?;
                    set(&mut out, m, max)?;
                    set(&mut out, l, max)?;
                } else {
                    let v = get(&out, p).saturating_add(1);
                    set(&mut out, p, v)?;
                }
            }
            "container" => {
                let (l, m) = (arg(&a, 1)?, arg(&a, 2)?);
                let max = get(&out, m).saturating_add(4);
                set(&mut out, m, max)?;
                set(&mut out, l, max)?;
            }
            "heal" => {
                let max = get(&out, arg(&a, 2)?);
                set(&mut out, arg(&a, 1)?, max)?;
            }
            "bottle" => {
                let (empty, full) = (arg(&a, 2)?, arg(&a, 3)?);
                // no empty bottle: nothing filled, the rest still done (a Big Poe is sold, its bottle empties again)
                for pair in a.get(1).copied().unwrap_or("").split(',') {
                    let Some((ok, it)) = pair.split_once(':') else { return fail(format!("bad bottle {pair}")) };
                    let (ok, it) = (value(ok)?, value(it)?);
                    if get(&out, ok) != 0 && get(&out, it) == empty {
                        set(&mut out, it, full)?;
                        break;
                    }
                }
            }
            other => return fail(format!("unknown effect {other}")),
        }
    }
    // sorted, as the game writes the list: a key added out of order is ignored when the save loads, and gone from the
    // next save the game writes (seen in game: a Gold Skulltula marked done was back)
    keys.sort_unstable();
    for k in keys.iter().chain([&0]) {
        out.extend(k.to_le_bytes());
    }
    match Save::read(&out) {
        Some(s) if item.done(&s) => Ok(out),
        _ => fail("the change does not read back"),
    }
}
