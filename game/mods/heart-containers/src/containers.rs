//! The boss heart containers Link has taken, and the pieces of heart he found (host/oot_heart_containers.c): what
//! Discord's status and `player.state()`'s `heartPieces` show. The mod's own game access: no hook site, the game data's flags and the player's RomFS.
//!
//! The game keeps the pieces Link holds, 0 to 3 (four make a heart), and nothing that counts the ones he found. The
//! total comes from his hearts instead: he starts with 3, each boss heart container he takes gives one, and every other
//! heart was four pieces, so
//!
//! ```text
//! pieces found = 4 * (hearts - 3 - containers taken) + pieces held
//! ```
//!
//! (exact, and it counts every piece, some of which the map's own heart icons do not mark). Each of the eight
//! dungeons with a boss places one container, an `Obj_Heart_Container` actor in its map file
//! (`Banc/<dungeon>/<dungeon>_Static.bcett.byml.zs`), and the game data keeps whether Link took it in a Bool64bitKey
//! flag named by the actor's 64-bit placement id. The ids are read from the player's own RomFS at the first use, not
//! written here: the map files are zstd frames made with the game's dictionary (`bcett.byml.zsdic`), a BYML inside.
//! Checked on a save at the Water Temple: five containers taken (Deku Tree to Fire), 9 hearts and 1 piece held, so 5
//! found, the pieces its map marks plus one it does not.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, Ordering};

use oot::flags::{Bool64Cursor, GameData};

/// The boss heart containers: one in each of the eight dungeons with a boss.
pub const CONTAINERS: usize = 8;

/// The eight dungeons with a boss, by their folder in the RomFS's `Banc`.
pub const DUNGEONS: [&str; CONTAINERS] = [
    "InsideTheDekuTree",
    "DodongoCavern",
    "InsideJabuJabuBelly",
    "ForestTemple",
    "FireTemple",
    "WaterTemple",
    "ShadowTemple",
    "SpiritTemple",
];

/// The container's actor, by its Gyaml.
pub const CONTAINER_GYAML: &str = "Obj_Heart_Container";

/// The most bytes a map file is read to.
const MAP_LIMIT: usize = 1 << 30;
/// The dictionary the map files' frames are made with, by its name in the game's `Pack/ZsDic.pack.zs`.
const MAP_DICTIONARY: &str = "bcett.byml.zsdic";

// ---- the map files: BYML, read with bounds (anything short or odd is "not found") ----

/// A BYML document's bytes, its byte order and its key and string tables.
struct Byml<'a> {
    d: &'a [u8],
    be: bool,
    keys: usize,
    strs: usize,
}

impl Byml<'_> {
    /// The `bytes`-byte number at `o` (at most 4), 0 when it is not all there.
    fn rd(&self, o: usize, bytes: usize) -> u32 {
        let n = self.d.len();
        if o > n || bytes > 4 || n - o < bytes {
            return 0;
        }
        let mut v = 0u32;
        for i in 0..bytes {
            let b = self.d[o + if self.be { bytes - 1 - i } else { i }];
            v |= u32::from(b) << (8 * i);
        }
        v
    }

    fn at(&self, o: usize, bytes: usize) -> usize {
        self.rd(o, bytes) as usize
    }

    fn rd64(&self, o: usize) -> u64 {
        let (a, b) = (u64::from(self.rd(o, 4)), u64::from(self.rd(o.saturating_add(4), 4)));
        if self.be { a << 32 | b } else { b << 32 | a }
    }

    /// Whether entry `i` of the string table at `table` is `text`.
    fn table_is(&self, table: usize, i: usize, text: &str) -> bool {
        let n = self.d.len();
        if table == 0 || table >= n || self.d[table] != 0xc2 || i >= self.at(table + 1, 3) {
            return false;
        }
        let at = table.saturating_add(self.at(table + 4 + 4 * i, 4));
        let t = text.as_bytes();
        at < n && n - at > t.len() && &self.d[at..at + t.len()] == t && self.d[at + t.len()] == 0
    }

    /// The value of `key` in the dictionary at `off`: its type, and its value word's place. `None` when it has none.
    fn get(&self, off: usize, key: &str) -> Option<(u8, usize)> {
        if off >= self.d.len() || self.d[off] != 0xc1 {
            return None;
        }
        let count = self.at(off + 1, 3);
        for i in 0..count {
            let e = off + 4 + 8 * i;
            if e + 8 > self.d.len() {
                return None;
            }
            if self.table_is(self.keys, self.at(e, 3), key) {
                return Some((self.d[e + 3], e + 4));
            }
        }
        None
    }
}

/// The 64-bit placement ids of the actors whose Gyaml is `gyaml` in the map file `d` (BYML, either byte order: a root
/// dictionary with `Actors`, a list of dictionaries with `Gyaml` and `Hash`), at most `cap` of them
/// (`heart_byml_actor_ids`). `None` when `d` is not a map file.
#[must_use]
pub fn byml_actor_ids(d: &[u8], gyaml: &str, cap: usize) -> Option<Vec<u64>> {
    if d.len() < 16 || !(d.starts_with(b"YB") || d.starts_with(b"BY")) {
        return None;
    }
    let mut b = Byml { d, be: d[0] == b'B', keys: 0, strs: 0 };
    b.keys = b.at(4, 4);
    b.strs = b.at(8, 4);
    let (t, word) = b.get(b.at(12, 4), "Actors")?;
    if t != 0xc0 {
        return None;
    }
    let list = b.at(word, 4);
    if list >= d.len() || d[list] != 0xc0 {
        return None;
    }
    let count = b.at(list + 1, 3);
    let types = list + 4;
    let values = types + ((count + 3) & !3);
    let mut found = Vec::new();
    for i in 0..count {
        if found.len() >= cap {
            break;
        }
        if types + i >= d.len() || d[types + i] != 0xc1 {
            continue;
        }
        let actor = b.at(values + 4 * i, 4);
        match b.get(actor, "Gyaml") {
            Some((0xa0, w)) if b.table_is(b.strs, b.at(w, 4), gyaml) => {}
            _ => continue,
        }
        match b.get(actor, "Hash") {
            // (64-bit: the word is where the number is)
            Some((0xd4 | 0xd5, w)) => found.push(b.rd64(b.at(w, 4))),
            Some((0xd3, w)) => found.push(u64::from(b.rd(w, 4))),
            _ => {}
        }
    }
    Some(found)
}

/// Pieces of heart found in all (`heart_pieces_total`), from Link's most life in quarter hearts, the boss containers
/// he has taken and the pieces he holds (0-3). `None` when they do not add up.
#[must_use]
pub fn pieces_total(max_life: i32, containers: i32, held: i32) -> Option<i32> {
    let containers_max = i32::try_from(CONTAINERS).unwrap_or(i32::MAX);
    if max_life < 12 || max_life % 4 != 0 || !(0..=containers_max).contains(&containers) || !(0..=3).contains(&held) {
        return None;
    }
    let total = 4 * (max_life / 4 - 3 - containers) + held;
    (0..=99).contains(&total).then_some(total)
}

// ---- the containers' ids, read once ----

/// The eight containers' ids, once all eight were found.
static IDS: OnceLock<[u64; CONTAINERS]> = OnceLock::new();
/// Whether the read was tried (it is tried once a run).
static TRIED: AtomicBool = AtomicBool::new(false);
/// Whether a thread was asked to read them.
static ASKED: AtomicBool = AtomicBool::new(false);

/// What a read of the containers' ids found: how many of the eight. (The C logged it; the caller logs
/// [`Loaded::line`].)
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Loaded {
    /// The containers found (8: all, and the total of pieces is known).
    pub found: usize,
}

impl Loaded {
    /// The log line.
    #[must_use]
    pub fn line(self) -> String {
        format!(
            "hearts: the boss heart containers: {} of {CONTAINERS} found in the RomFS{}",
            self.found,
            if self.found == CONTAINERS { "" } else { " (no total of the pieces of heart)" }
        )
    }
}

/// Reads the containers' ids from the RomFS (a few map files: on a thread of its own, never the game's), once a run
/// (`hos_oot_heart_containers_load`): `None` when it was tried before or the RomFS is not ready yet (then a later
/// call tries).
pub fn load() -> Option<Loaded> {
    if TRIED.load(Ordering::Acquire) || !host_sys::romfs::ready() || TRIED.swap(true, Ordering::AcqRel) {
        return None;
    }
    let mut ids = [0u64; CONTAINERS];
    let mut got = 0;
    for dungeon in DUNGEONS {
        // (each map a frame made with bcett.byml.zsdic: the host finds it by the frame's dictionary id, or by that name
        // for a frame that names none)
        let path = format!("Banc/{dungeon}/{dungeon}_Static.bcett.byml.zs");
        let Some(map) = host_sys::romfs::read_zs_named(&path, MAP_LIMIT, Some(MAP_DICTIONARY)) else { continue };
        if let Some(one) = byml_actor_ids(&map, CONTAINER_GYAML, 1)
            && let [id] = one[..]
        {
            ids[got] = id;
            got += 1;
        }
    }
    if got == CONTAINERS {
        let _ = IDS.set(ids);
    }
    Some(Loaded { found: got })
}

/// [`load`] on a thread of its own, once (`hos_oot_heart_containers_want`: `player.state()`'s `heartPieces`, at its
/// first ask). Any thread; at once after the first. The read's line is logged there.
pub fn want() {
    if ASKED.swap(true, Ordering::AcqRel) {
        return;
    }
    let spawned = std::thread::Builder::new().name("heart containers".into()).stack_size(256 << 10).spawn(|| {
        if let Some(l) = load() {
            host_sys::log::info(&l.line());
        }
    });
    if spawned.is_err() {
        // (no thread: asked again later)
        ASKED.store(false, Ordering::Release);
    }
}

/// Whether the containers' ids are read.
#[must_use]
pub fn ready() -> bool {
    IDS.get().is_some()
}

/// How many of the containers Link has taken, with where each one's flag was found kept between reads
/// (`hos_oot_heart_containers_taken`). Its user keeps it (one reader at a time).
#[derive(Debug, Clone, Default)]
pub struct Taken {
    cursors: [Bool64Cursor; CONTAINERS],
}

impl Taken {
    /// Nothing found yet.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    /// How many of the eight Link has taken: `None` when not known (the ids not read, no game data, or a flag that
    /// cannot be read).
    pub fn taken(&mut self, data: Option<GameData>) -> Option<i32> {
        let ids = IDS.get()?;
        let data = data?;
        let mut taken = 0;
        for (id, cursor) in ids.iter().zip(&mut self.cursors) {
            taken += i32::from(data.bool64(*id, cursor)?);
        }
        Some(taken)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A little-endian BYML: a root dictionary with Actors, a list of one dictionary {Gyaml, Hash} (a u64 Hash).
    fn map_file(gyaml: &str, id: u64) -> Vec<u8> {
        map_file_as(gyaml, id, false, false)
    }

    /// [`map_file`] in either byte order, its Hash a u64 or (`u32`) a u32 of the id's low half: the TypeScript port's
    /// fixture (game/mods/heart-containers/test/map-file.ts) is this, byte for byte.
    fn map_file_as(gyaml: &str, id: u64, be: bool, u32_hash: bool) -> Vec<u8> {
        let mut d = vec![0u8; 0x100];
        let put = |d: &mut Vec<u8>, o: usize, v: u32| {
            d[o..o + 4].copy_from_slice(&if be { v.to_be_bytes() } else { v.to_le_bytes() });
        };
        // (a 3-byte count or index after a type byte: its own order)
        let put3 = |d: &mut Vec<u8>, o: usize, v: u32| {
            let b = v.to_le_bytes();
            let three = if be { [b[2], b[1], b[0]] } else { [b[0], b[1], b[2]] };
            d[o..o + 3].copy_from_slice(&three);
        };
        d[0..2].copy_from_slice(if be { b"BY" } else { b"YB" });
        // keys table at 0x10: "Actors", "Gyaml", "Hash"
        put(&mut d, 4, 0x10);
        put(&mut d, 8, 0x40);
        put(&mut d, 12, 0x60);
        d[0x10] = 0xc2;
        put3(&mut d, 0x11, 3);
        put(&mut d, 0x14, 0x10);
        put(&mut d, 0x18, 0x17);
        put(&mut d, 0x1c, 0x1d);
        d[0x20..0x27].copy_from_slice(b"Actors\0");
        d[0x27..0x2d].copy_from_slice(b"Gyaml\0");
        d[0x2d..0x32].copy_from_slice(b"Hash\0");
        // strings at 0x40: the gyaml
        d[0x40] = 0xc2;
        put3(&mut d, 0x41, 1);
        put(&mut d, 0x44, 8);
        d[0x48..0x48 + gyaml.len()].copy_from_slice(gyaml.as_bytes());
        // root at 0x60: {Actors: list at 0x70}
        d[0x60] = 0xc1;
        put3(&mut d, 0x61, 1);
        put3(&mut d, 0x64, 0); // key 0
        d[0x67] = 0xc0;
        put(&mut d, 0x68, 0x70);
        // the list at 0x70: one dictionary at 0x80
        d[0x70] = 0xc0;
        put3(&mut d, 0x71, 1);
        d[0x74] = 0xc1;
        put(&mut d, 0x78, 0x80);
        // the actor at 0x80: {Gyaml: string 0, Hash: u64 at 0xa0}
        d[0x80] = 0xc1;
        put3(&mut d, 0x81, 2);
        put3(&mut d, 0x84, 1);
        d[0x87] = 0xa0;
        put(&mut d, 0x88, 0);
        put3(&mut d, 0x8c, 2);
        if u32_hash {
            d[0x8f] = 0xd3;
            put(&mut d, 0x90, id as u32);
        } else {
            d[0x8f] = 0xd5;
            put(&mut d, 0x90, 0xa0);
            d[0xa0..0xa8].copy_from_slice(&if be { id.to_be_bytes() } else { id.to_le_bytes() });
        }
        d
    }

    #[test]
    fn the_container_is_found_by_its_gyaml() {
        let d = map_file(CONTAINER_GYAML, 0x1122_3344_5566_7788);
        assert_eq!(byml_actor_ids(&d, CONTAINER_GYAML, 1), Some(vec![0x1122_3344_5566_7788]));
        assert_eq!(byml_actor_ids(&d, "Obj_Heart", 1), Some(vec![]), "a prefix is not the name");
        assert_eq!(byml_actor_ids(&d[..12], CONTAINER_GYAML, 1), None);
        assert_eq!(byml_actor_ids(b"SARC and more bytes", CONTAINER_GYAML, 1), None);
        // (cut anywhere, nothing faults)
        for n in 16..d.len() {
            let _ = byml_actor_ids(&d[..n], CONTAINER_GYAML, 1);
        }
    }

    #[test]
    fn the_typescript_ports_cases() {
        // (game/mods/heart-containers/test/parity.test.ts asks the port these, with the same fixture: the answers
        // here are the native ones it must give)
        let id = 0x8000_0000_0000_0001;
        assert_eq!(byml_actor_ids(&map_file_as(CONTAINER_GYAML, id, true, false), CONTAINER_GYAML, 1), Some(vec![id]));
        assert_eq!(
            byml_actor_ids(&map_file_as(CONTAINER_GYAML, 0xdead_beef, false, true), CONTAINER_GYAML, 1),
            Some(vec![0xdead_beef]),
            "a 32-bit Hash"
        );
        assert_eq!(byml_actor_ids(&map_file("Obj_Heart_Piece", id), CONTAINER_GYAML, 1), Some(vec![]), "another actor");
        assert_eq!(byml_actor_ids(&map_file(CONTAINER_GYAML, id), CONTAINER_GYAML, 0), Some(vec![]), "cap 0");
        assert_eq!(Loaded { found: 8 }.line(), "hearts: the boss heart containers: 8 of 8 found in the RomFS");
        assert_eq!(
            Loaded { found: 5 }.line(),
            "hearts: the boss heart containers: 5 of 8 found in the RomFS (no total of the pieces of heart)"
        );
        assert_eq!(DUNGEONS[0], "InsideTheDekuTree");
        assert_eq!(DUNGEONS[7], "SpiritTemple");
        assert_eq!(MAP_DICTIONARY, "bcett.byml.zsdic");
    }

    #[test]
    fn the_pieces_add_up() {
        assert_eq!(pieces_total(36, 5, 1), Some(5), "the Water Temple's save");
        assert_eq!(pieces_total(12, 0, 0), Some(0));
        assert_eq!(pieces_total(13, 0, 0), None, "not whole hearts");
        assert_eq!(pieces_total(12, 9, 0), None);
        assert_eq!(pieces_total(12, 1, 0), None, "less than none");
        assert_eq!(pieces_total(20, 0, 4), None);
    }
}
