//! The merged-file step: files made on this PC from the RomFS layers and the parts the mods ship, served in the place
//! of the files they are made of. Ported in its role from `host/romfs_merge.c` (Modding API spec 6.1); the loader runs
//! it once every layer is added and before the resource size table is fitted (`Loader::publish_layers`), so the size
//! table sizes the files made. assets/modding/docs/files.md is the mod author's guide.
//!
//! **The parts** ([`Parts`]), each with its mod's layer:
//!
//! - **Member files**: a mod's `romfs/<archive>/<member>`, a folder named as an archive (its name ends in `.zs`). The
//!   member's new bytes go into that archive (added when it lacks it) and into every other pack of the game's that
//!   carries a member of that path (replaced only there): the game loads a file by its path once, from whichever pack
//!   it reads first, so every copy has to agree. Two mods' member files of one path: the last layer's is used.
//! - **Typed patches** (`crate::patch`): a mod's `patches/<any path>.json`, and the patches its content stage wrote
//!   (`patches/` of the stage's folder). A patch's target is a file of the RomFS (what the layers serve, or the game's
//!   own) or else a member of the packs, changed in every pack that carries it. The patches of one target apply in the
//!   layers' order, each mod's in its files' paths' order, onto the file the layers serve (or the member a member file
//!   puts in); a mod lower in the list that serves the whole file wins over the patches of mods above it (for a pack's
//!   member: only when its copy changes that member). Two mods that write one key to different effects are a conflict,
//!   said in the log. A texts patch changes a text archive (`crate::text`); every other kind a BYML file.
//! - **New packs** of the content stage (`packs/<name>.txt`, `crate::pack`): the pack of the actor a new actor copies,
//!   as the layers serve it once every member and patch is in, made the new actor's pack and served at
//!   `Pack/Actor/<name>.pack.zs`.
//!
//! **The cache.** Each file made is written in `modcache/files/` under a name of the content it is made of (a patched
//! file's: the file it was made of and the patches' texts; an archive's: its members put; a new pack's: its bytes),
//! so a start with the same files finds it made and writes nothing. Which of the game's packs carry which members is
//! read once, when a member file or a member's patch first needs it, and kept in `modcache/members.txt` (by the packs'
//! paths and sizes). With no part in any mod nothing is read and nothing is written.
//!
//! Not here yet (game/README.md, Stand-ins): the archives several mods ship whole are not made one (the last layer's
//! is served whole); a new actor's skin and model checks (`skin` lines) are not made, and trees that add nodes are
//! refused (the game's tree schema is not made).

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use crate::byml::Document;
use crate::layers::{self, Builder};
use crate::patch::{Patch, PatchKind, PatchUse};
use crate::sarc::{self, Put, PutStatus};
use crate::text::{self, Tags};

/// The made files' folder in `modcache/`.
pub const FILES_DIR: &str = "files";
/// The record of which game packs carry which members, in `modcache/`.
pub const MEMBERS_FILE: &str = "members.txt";
/// The record's first line.
const MEMBERS_RECORD: &str = "longshot pack members 1";
/// Bytes of a file read (an archive, a member file, a pack): the game's largest pack is 24 MiB.
pub const PART_MAX: usize = 256 << 20;
/// Bytes of a patch file read (it must be shorter than [`crate::patch::MAX`]).
const PATCH_MAX: usize = crate::patch::MAX;
/// How deep the game's `Pack/` folder is walked.
const PACK_DEPTH: usize = 8;
/// Lines of conflicts and failures logged, at most.
const LINES: usize = 32;

/// What the step reads and writes: the game's RomFS, the mods' files and the cache. [`HostRom`] is the game's; tests
/// give their own.
pub trait Rom {
    /// A file of the game's RomFS by its path (its letters in any case), decoded when it is a `.zs`; `None` when the
    /// game has none.
    fn game(&self, rel: &str) -> Option<Vec<u8>>;
    /// A folder of the game's RomFS: each entry's name and whether it is a folder; `None` when there is none.
    fn game_list(&self, rel: &str) -> Option<Vec<(String, bool)>>;
    /// A game file's size, `None` when the game has none.
    fn game_size(&self, rel: &str) -> Option<u64>;
    /// A host file (a mod's, or one made in the cache) read whole, decoded when `zs`; `None` when it cannot be.
    fn host(&self, path: &Path, zs: bool) -> Option<Vec<u8>>;
    /// Whether a host file is there.
    fn exists(&self, path: &Path) -> bool;
    /// `data` written at `path` whole (its folders made), as a zstd frame when `zs`: whether it was written.
    fn write(&self, path: &Path, data: &[u8], zs: bool) -> bool;
}

/// The host's side: the game's RomFS through `host-sys`, the files of this PC. A text archive is the one the build
/// reworded for the PC where there is one ([`crate::texts`]), so a texts patch keeps that wording.
#[derive(Debug)]
pub struct HostRom {
    texts: crate::texts::Texts,
}

impl HostRom {
    /// The host's, with the texts as this run serves them.
    #[must_use]
    pub fn new() -> HostRom {
        HostRom { texts: crate::texts::Texts::from_host() }
    }
}

impl Default for HostRom {
    fn default() -> HostRom {
        HostRom::new()
    }
}

impl Rom for HostRom {
    fn game(&self, rel: &str) -> Option<Vec<u8>> {
        if let Some(pc) = self.texts.file(&layers::key(rel), None) {
            return host_sys::files::zs_read(&pc, PART_MAX);
        }
        let spelled = host_sys::romfs::case(rel)?;
        if is_zs(&spelled) {
            host_sys::romfs::read_zs(&spelled, PART_MAX)
        } else {
            host_sys::romfs::read(&spelled, PART_MAX)
        }
    }
    fn game_list(&self, rel: &str) -> Option<Vec<(String, bool)>> {
        Some(host_sys::romfs::list(rel)?.into_iter().map(|e| (e.name, e.is_dir)).collect())
    }
    fn game_size(&self, rel: &str) -> Option<u64> {
        host_sys::romfs::stat(&host_sys::romfs::case(rel)?)
    }
    fn host(&self, path: &Path, zs: bool) -> Option<Vec<u8>> {
        if zs {
            return host_sys::files::zs_read(path, PART_MAX);
        }
        let meta = std::fs::metadata(path).ok()?;
        if meta.len() > PART_MAX as u64 {
            return None;
        }
        std::fs::read(path).ok()
    }
    fn exists(&self, path: &Path) -> bool {
        path.is_file()
    }
    fn write(&self, path: &Path, data: &[u8], zs: bool) -> bool {
        if let Some(dir) = path.parent()
            && std::fs::create_dir_all(dir).is_err()
        {
            return false;
        }
        if zs {
            return host_sys::files::zs_write(path, data);
        }
        let mut tmp = path.as_os_str().to_owned();
        tmp.push(".new");
        let tmp = PathBuf::from(tmp);
        if std::fs::write(&tmp, data).is_err() || std::fs::rename(&tmp, path).is_err() {
            let _ = std::fs::remove_file(&tmp);
            return false;
        }
        true
    }
}

/// A typed patch file of a mod's.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PatchFile {
    /// Its mod's layer.
    pub layer: usize,
    /// Its path in the mod's folder, for the log and the order (`patches/x.json`, `content/patches/x.json`).
    pub name: String,
    /// The file on this PC.
    pub host: PathBuf,
}

/// A member file of a mod's (`romfs/<archive>/<member>`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MemberFile {
    /// Its mod's layer.
    pub layer: usize,
    /// The archive's RomFS path, as the mod spells it (`Pack/Actor/Enemy_X.pack.zs`).
    pub archive: String,
    /// The member's path inside the archive, as the mod spells it.
    pub member: String,
    /// The file on this PC.
    pub host: PathBuf,
}

/// A new pack of a content stage's (`packs/<name>.txt` of its folder).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct NewPack {
    /// Its mod's layer.
    pub layer: usize,
    /// The spec on this PC.
    pub spec: PathBuf,
    /// The stage's folder, which the spec's files are read from.
    pub dir: PathBuf,
}

/// Every part the mods ship, as the loader's walk found them, in the layers' order.
#[derive(Debug, Clone, Default)]
pub struct Parts {
    /// Typed patch files.
    pub patches: Vec<PatchFile>,
    /// Member files.
    pub members: Vec<MemberFile>,
    /// New packs.
    pub packs: Vec<NewPack>,
}

impl Parts {
    /// Whether no mod ships any part.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.patches.is_empty() && self.members.is_empty() && self.packs.is_empty()
    }
}

/// What one layer's parts came to.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Count {
    /// Its patch files.
    pub patch_files: usize,
    /// Those that are not patch files.
    pub patch_bad: usize,
    /// Those applied (some of their ops at least).
    pub patched: usize,
    /// Those with ops that do not apply, or whose target is in no file.
    pub patch_failed: usize,
    /// Those whose target a mod lower in the list serves whole.
    pub patch_taken: usize,
    /// Its member files.
    pub members: usize,
    /// Those that went into a pack.
    pub members_used: usize,
    /// Those a mod lower in the list put in instead, or that went nowhere.
    pub members_unused: usize,
    /// Its new packs made.
    pub packs: usize,
    /// Its new packs that could not be made.
    pub packs_failed: usize,
    /// The first conflict it is in, in words.
    pub conflict: String,
}

/// What the step did.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Merged {
    /// Each layer's counts, by its number.
    pub counts: BTreeMap<usize, Count>,
    /// Files served from the cache in the place of others (made now or found made).
    pub served: usize,
    /// Of those, the files written now.
    pub written: usize,
}

/// Whether a path names a zstd frame (`.zs`, any case).
fn is_zs(rel: &str) -> bool {
    rel.len() >= 3 && rel.as_bytes()[rel.len() - 3..].eq_ignore_ascii_case(b".zs")
}

/// FNV-1a 64 over `bytes`, from `h`.
fn mix(h: u64, bytes: &[u8]) -> u64 {
    bytes.iter().fold(h, |h, &c| (h ^ u64::from(c)).wrapping_mul(0x100_0000_01b3))
}

/// FNV-1a 64 over a string and a NUL after it, from `h`.
fn mix_str(h: u64, s: &str) -> u64 {
    mix(mix(h, s.as_bytes()), &[0])
}

const SEED: u64 = 0xcbf2_9ce4_8422_2325;

/// The last part of a path.
fn leaf(rel: &str) -> &str {
    rel.rsplit('/').next().unwrap_or(rel)
}

/// A patch read, with its file's text (what a made file's name is of).
struct Read {
    file: usize,
    patch: Patch,
    text: Vec<u8>,
}

/// The step's state while it runs.
struct Step<'a, 'l, 'b> {
    b: &'b mut Builder<'l>,
    rom: &'a dyn Rom,
    files_dir: PathBuf,
    cache_dir: &'a Path,
    names: &'a dyn Fn(usize) -> String,
    out: Merged,
    lines: usize,
    /// Which game packs carry each member, read once when first needed.
    carriers: Option<BTreeMap<String, Vec<String>>>,
    /// The members to put into each pack (by its key): its spelling and each member's new bytes, by name.
    puts: BTreeMap<String, (String, BTreeMap<String, PutOne>)>,
}

/// One member to put into a pack.
struct PutOne {
    data: Vec<u8>,
    /// A member the pack lacks is not added (a carrier other than the archive a member file names).
    only_replace: bool,
}

impl Step<'_, '_, '_> {
    fn count(&mut self, layer: usize) -> &mut Count {
        self.out.counts.entry(layer).or_default()
    }

    fn say(&mut self, line: &str) {
        if self.lines < LINES {
            host_sys::log::info(&format!("mods: {line}"));
        } else if self.lines == LINES {
            host_sys::log::info("mods: (more lines of the merged files are left out)");
        }
        self.lines = self.lines.saturating_add(1);
    }

    /// The bytes the layers serve for a RomFS path, decoded, and the layer of its top copy (`None`: the game's own).
    fn served(&self, rel: &str) -> Option<(Vec<u8>, Option<usize>)> {
        let zs = is_zs(rel);
        if let Some(e) = self.b.find(&layers::key(rel)) {
            if e.is_dir() {
                return None;
            }
            let top = e.top().map(|t| t.layer);
            if let Some(m) = e.made() {
                return self.rom.host(m, zs).map(|d| (d, top));
            }
            if let Some(t) = e.top() {
                return self.rom.host(&t.host, zs).map(|d| (d, top));
            }
        }
        self.rom.game(rel).map(|d| (d, None))
    }

    /// Whether the layers or the game have a file at a RomFS path.
    fn is_file(&self, rel: &str) -> bool {
        match self.b.find(&layers::key(rel)) {
            Some(e) if e.is_dir() => false,
            Some(e) if e.top().is_some() || e.made().is_some() => true,
            _ => self.rom.game_size(rel).is_some(),
        }
    }

    /// A made file written into the cache (unless it is there already) under a name of `key`, and served at `rel` in
    /// the place of what the layers had there.
    fn serve(&mut self, rel: &str, key: u64, data: &[u8]) -> bool {
        let path = self.files_dir.join(format!("{key:016x}.{}", leaf(rel)));
        if !self.rom.exists(&path) {
            if !self.rom.write(&path, data, is_zs(rel)) {
                host_sys::log::warn(&format!(
                    "mods: cannot write {}: {rel} is served as the layers have it",
                    path.display()
                ));
                return false;
            }
            self.out.written += 1;
        }
        let k = layers::key(rel);
        self.b.path(&k, rel);
        self.b.made(&k, Some(&path));
        self.out.served += 1;
        true
    }

    /// The game's packs that carry each member (`Pack/` and below, `*.pack.zs`): read from the record when it was made
    /// of the same packs, else looked into now and the record written.
    fn carriers(&mut self) -> &BTreeMap<String, Vec<String>> {
        if self.carriers.is_none() {
            let made = self.read_carriers();
            self.carriers = Some(made);
        }
        self.carriers.get_or_insert_with(BTreeMap::new)
    }

    fn read_carriers(&self) -> BTreeMap<String, Vec<String>> {
        let t0 = host_sys::time::now_ns();
        let mut packs: Vec<(String, u64)> = Vec::new();
        walk_packs(self.rom, "Pack", 0, &mut packs);
        packs.sort();
        let key = packs
            .iter()
            .fold(mix_str(SEED, MEMBERS_RECORD), |h, (rel, size)| mix(mix_str(h, rel), &size.to_le_bytes()));
        let head = format!("{MEMBERS_RECORD}\nkey {key:016x}\n");
        let record = self.cache_dir.join(MEMBERS_FILE);
        let mut out: BTreeMap<String, Vec<String>> = BTreeMap::new();
        if let Some(text) = self.rom.host(&record, false)
            && text.starts_with(head.as_bytes())
        {
            for line in String::from_utf8_lossy(&text[head.len()..]).lines() {
                if let Some((pack, member)) = line.split_once('\t') {
                    out.entry(member.to_owned()).or_default().push(pack.to_owned());
                }
            }
            return out;
        }
        let mut text = head;
        for (rel, _) in &packs {
            let Some(data) = self.rom.game(rel) else { continue };
            let Ok(members) = sarc::members(&data) else { continue };
            for m in members {
                // (a member's name is a line of the record: no control characters)
                let Some(name) = m.name_str().filter(|n| !n.bytes().any(|c| c < 0x20 || c == 0x7f)) else { continue };
                out.entry(name.to_owned()).or_default().push(rel.clone());
                text.push_str(rel);
                text.push('\t');
                text.push_str(name);
                text.push('\n');
            }
        }
        if !self.rom.write(&record, text.as_bytes(), false) {
            host_sys::log::warn(&format!(
                "mods: cannot write {}: the game's packs are looked into again at the next start",
                record.display()
            ));
        }
        host_sys::log::info(&format!(
            "mods: the game's packs looked into for their members ({} packs, {} member paths), {} ms",
            packs.len(),
            out.len(),
            (host_sys::time::now_ns() - t0) / 1_000_000
        ));
        out
    }

    /// The member as it goes into a pack now: one put this step already, else the pack's as the layers serve it.
    fn member_now(&self, pack: &str, member: &str) -> Option<Vec<u8>> {
        if let Some((_, puts)) = self.puts.get(&layers::key(pack))
            && let Some(p) = puts.get(member)
        {
            return Some(p.data.clone());
        }
        let (data, _) = self.served(pack)?;
        sarc::find(&data, member.as_bytes()).ok()?.first().map(|d| d.to_vec())
    }

    fn put(&mut self, pack: &str, member: &str, data: Vec<u8>, only_replace: bool) {
        let e = self.puts.entry(layers::key(pack)).or_insert_with(|| (pack.to_owned(), BTreeMap::new()));
        let only_replace = e.1.get(member).map_or(only_replace, |p| p.only_replace && only_replace);
        e.1.insert(member.to_owned(), PutOne { data, only_replace });
    }

    /// The top layer of a pack, when it is a mod's copy that changes `member` from the game's (a mod lower in the list
    /// that serves the whole pack with its own change of the member wins over the parts of mods above it).
    fn pack_changes(&self, pack: &str, member: &str) -> Option<usize> {
        let (served, top) = self.served(pack)?;
        let top = top?;
        let theirs = sarc::find(&served, member.as_bytes()).ok()?.first().map(|d| d.to_vec());
        let game =
            self.rom.game(pack).and_then(|g| sarc::find(&g, member.as_bytes()).ok()?.first().map(|d| d.to_vec()));
        (theirs != game).then_some(top)
    }

    /// The member files: each member's last layer's file into the archive it names (added there when it lacks it) and
    /// into every game pack that carries it.
    fn members(&mut self, parts: &Parts) {
        let mut by: BTreeMap<(String, String), Vec<&MemberFile>> = BTreeMap::new();
        for m in &parts.members {
            self.count(m.layer).members += 1;
            by.entry((layers::key(&m.archive), m.member.clone())).or_default().push(m);
        }
        for ((_, member), mut files) in by {
            files.sort_by_key(|m| m.layer);
            let Some(&last) = files.last() else { continue };
            for lost in &files[..files.len() - 1] {
                self.count(lost.layer).members_unused += 1;
                let line = format!(
                    "{}'s {}/{member} is not used: {} (lower in the list) puts its own in",
                    (self.names)(lost.layer),
                    lost.archive,
                    (self.names)(last.layer)
                );
                self.say(&line);
            }
            let Some(data) = self.rom.host(&last.host, false) else {
                self.count(last.layer).members_unused += 1;
                continue;
            };
            let mut packs: Vec<(String, bool)> = Vec::new();
            if self.is_file(&last.archive) {
                packs.push((last.archive.clone(), false));
            }
            let named = layers::key(&last.archive);
            let carriers = self.carriers().get(&member).cloned().unwrap_or_default();
            packs.extend(carriers.into_iter().filter(|p| layers::key(p) != named).map(|p| (p, true)));
            let mut used = false;
            for (pack, only_replace) in packs {
                // (a mod lower in the list whose whole copy of the pack changes the member wins)
                if self.pack_changes(&pack, &member).is_some_and(|top| top > last.layer) {
                    continue;
                }
                self.put(&pack, &member, data.clone(), only_replace);
                used = true;
            }
            let c = self.count(last.layer);
            if used {
                c.members_used += 1;
            } else {
                c.members_unused += 1;
                let line = format!(
                    "{}'s {}/{member} goes nowhere: no archive of that path, and no game pack carries it",
                    (self.names)(last.layer),
                    last.archive
                );
                self.say(&line);
            }
        }
    }

    /// The patches of one target applied to `base` (a BYML document or a text archive): the bytes made, `None` when
    /// nothing applied. Says the conflicts and the ops that failed, and counts each file.
    fn apply(&mut self, target: &str, base: &[u8], reads: &[&Read], parts: &Parts) -> Option<Vec<u8>> {
        let uses: Vec<PatchUse<'_>> = reads
            .iter()
            .map(|r| PatchUse {
                patch: &r.patch,
                layer: i32::try_from(parts.patches[r.file].layer).unwrap_or(i32::MAX),
            })
            .collect();
        let texts = reads.iter().any(|r| r.patch.kind == PatchKind::Texts);
        let (made, failures) = if texts {
            let out = text::apply(base, &uses, Tags::game());
            (out.archive, out.failures)
        } else {
            match Document::read(base) {
                Ok(mut doc) => {
                    let out = crate::patch::apply(&mut doc, &uses);
                    let made = if out.applied > 0 { doc.write().ok() } else { None };
                    (made, out.failures)
                }
                Err(e) => {
                    for r in reads {
                        let layer = parts.patches[r.file].layer;
                        self.count(layer).patch_failed += 1;
                        let line = format!(
                            "{}'s {}: {target} is no BYML file ({e})",
                            (self.names)(layer),
                            parts.patches[r.file].name
                        );
                        self.say(&line);
                    }
                    return None;
                }
            }
        };
        for c in crate::patch::conflicts(&uses) {
            let (lose, win) = (parts.patches[reads[c.loser].file].layer, parts.patches[reads[c.winner].file].layer);
            let (a, b) = ((self.names)(lose), (self.names)(win));
            let words =
                format!("Both {a} and {b} set {}'s {}: {b}'s is used", leaf(target), c.path.trim_start_matches('/'));
            for layer in [lose, win] {
                let k = self.count(layer);
                if k.conflict.is_empty() {
                    k.conflict.clone_from(&words);
                }
            }
            self.say(&words);
        }
        let mut failed: BTreeSet<usize> = BTreeSet::new();
        for f in &failures {
            if !failed.insert(f.patch) {
                continue;
            }
            let p = &parts.patches[reads[f.patch].file];
            let line = format!(
                "{}'s {}: op {} does not apply to {target}: {}",
                (self.names)(p.layer),
                p.name,
                f.op + 1,
                f.why
            );
            self.say(&line);
        }
        for (u, r) in reads.iter().enumerate() {
            let layer = parts.patches[r.file].layer;
            if failed.contains(&u) {
                self.count(layer).patch_failed += 1;
            }
            if made.is_some() {
                self.count(layer).patched += 1;
            }
        }
        made
    }

    /// The patches whose layer is below `top` are taken by that layer's whole copy: said and left out.
    fn keep_above<'r>(&mut self, target: &str, reads: &[&'r Read], top: Option<usize>, parts: &Parts) -> Vec<&'r Read> {
        let mut kept = Vec::new();
        for &r in reads {
            let p = &parts.patches[r.file];
            match top {
                Some(top) if top > p.layer => {
                    self.count(p.layer).patch_taken += 1;
                    let line = format!(
                        "{}'s {} is not used: {} (lower in the list) serves {target} whole",
                        (self.names)(p.layer),
                        p.name,
                        (self.names)(top)
                    );
                    self.say(&line);
                }
                _ => kept.push(r),
            }
        }
        kept
    }

    /// The typed patches: each target's, onto the file the layers serve, or onto the member in every pack that
    /// carries it.
    fn patches(&mut self, parts: &Parts) {
        let mut reads: Vec<Read> = Vec::new();
        for (i, f) in parts.patches.iter().enumerate() {
            self.count(f.layer).patch_files += 1;
            let text = self.rom.host(&f.host, false).filter(|t| t.len() < PATCH_MAX);
            match text.as_deref().map(Patch::parse) {
                Some(Ok(patch)) => reads.push(Read { file: i, patch, text: text.unwrap_or_default() }),
                Some(Err(e)) => {
                    self.count(f.layer).patch_bad += 1;
                    let line = format!("{}'s {} is not a patch file: {e}", (self.names)(f.layer), f.name);
                    self.say(&line);
                }
                None => {
                    self.count(f.layer).patch_bad += 1;
                    let line = format!("{}'s {} cannot be read", (self.names)(f.layer), f.name);
                    self.say(&line);
                }
            }
        }
        // (by target, then the layers' order, then the file's path)
        reads.sort_by(|a, b| {
            let (pa, pb) = (&parts.patches[a.file], &parts.patches[b.file]);
            (layers::key(&a.patch.target), pa.layer, &pa.name).cmp(&(layers::key(&b.patch.target), pb.layer, &pb.name))
        });
        let mut at = 0;
        while at < reads.len() {
            let key = layers::key(&reads[at].patch.target);
            let end =
                reads[at..].iter().position(|r| layers::key(&r.patch.target) != key).map_or(reads.len(), |n| at + n);
            let group: Vec<&Read> = reads[at..end].iter().collect();
            let target = group[0].patch.target.clone();
            if self.is_file(&target) {
                self.patch_file(&target, &group, parts);
            } else {
                self.patch_member(&target, &group, parts);
            }
            at = end;
        }
    }

    fn patch_file(&mut self, target: &str, group: &[&Read], parts: &Parts) {
        let Some((base, top)) = self.served(target) else {
            for r in group {
                let p = &parts.patches[r.file];
                self.count(p.layer).patch_failed += 1;
            }
            let line = format!("{target} cannot be read: its patches are not applied");
            self.say(&line);
            return;
        };
        let kept = self.keep_above(target, group, top, parts);
        if kept.is_empty() {
            return;
        }
        let Some(made) = self.apply(target, &base, &kept, parts) else { return };
        let mut key = mix_str(mix(SEED, b"longshot merged file 1"), target);
        key = mix(key, &mix(SEED, &base).to_le_bytes());
        for r in &kept {
            key = mix(key, &r.text);
        }
        self.serve(target, key, &made);
    }

    fn patch_member(&mut self, member: &str, group: &[&Read], parts: &Parts) {
        let carriers = self.carriers().get(member).cloned().unwrap_or_default();
        // (the packs a member file of this path goes into, though no game pack carries it)
        let mut packs: Vec<String> = carriers;
        for (pack, puts) in self.puts.values() {
            if puts.contains_key(member) && !packs.iter().any(|p| layers::key(p) == layers::key(pack)) {
                packs.push(pack.clone());
            }
        }
        if packs.is_empty() {
            for r in group {
                let p = &parts.patches[r.file];
                self.count(p.layer).patch_failed += 1;
                let line =
                    format!("{}'s {}: {member} is in no file, and no pack carries it", (self.names)(p.layer), p.name);
                self.say(&line);
            }
            return;
        }
        // (the member file a mod put in wins over the patches of mods above it, as a whole copy of the pack does)
        let file_layer = parts.members.iter().filter(|m| m.member == member).map(|m| m.layer).max();
        let mut said = false;
        for pack in packs {
            let top = self.pack_changes(&pack, member).into_iter().chain(file_layer).max();
            let kept = if said {
                group.iter().copied().filter(|r| top.is_none_or(|t| t <= parts.patches[r.file].layer)).collect()
            } else {
                self.keep_above(member, group, top, parts)
            };
            if kept.is_empty() {
                continue;
            }
            let Some(base) = self.member_now(&pack, member) else { continue };
            // (the conflicts and failures said once, at the first pack)
            let made = if said {
                apply_quiet(&base, &kept, parts)
            } else {
                said = true;
                self.apply(member, &base, &kept, parts)
            };
            if let Some(made) = made {
                self.put(&pack, member, made, true);
            }
        }
    }

    /// Every pack with members to put into it written again and served in its place.
    fn write_packs(&mut self) {
        let puts = std::mem::take(&mut self.puts);
        for (_, (pack, members)) in puts {
            let Some((base, _)) = self.served(&pack) else { continue };
            let list: Vec<Put<'_>> = members
                .iter()
                .map(|(name, p)| Put { name: name.as_str(), data: &p.data, only_replace: p.only_replace })
                .collect();
            let out = match sarc::put(&base, &list, PART_MAX) {
                Ok(out) => out,
                Err(e) => {
                    let line = format!("{pack} cannot be read as an archive ({e}): its members are not put in");
                    self.say(&line);
                    continue;
                }
            };
            for (q, s) in list.iter().zip(&out.status) {
                if *s == PutStatus::Not && !q.only_replace {
                    let line =
                        format!("{}/{} cannot be put in (its name, or the archive holds it twice)", pack, q.name);
                    self.say(&line);
                }
            }
            let Some(archive) = out.archive else { continue };
            let mut key = mix_str(mix(SEED, b"longshot pack put 1"), &pack);
            key = mix(key, &mix(SEED, &base).to_le_bytes());
            for q in &list {
                key = mix(mix_str(key, q.name), &mix(SEED, q.data).to_le_bytes());
            }
            self.serve(&pack, key, &archive);
        }
    }

    /// The content stages' new packs, each made of the pack the layers serve for the actor it copies.
    fn new_packs(&mut self, parts: &Parts) {
        for np in &parts.packs {
            let Some(spec) = self.rom.host(&np.spec, false) else {
                self.count(np.layer).packs_failed += 1;
                continue;
            };
            let Some((name, from)) = crate::pack::names(&spec) else {
                self.count(np.layer).packs_failed += 1;
                let line = format!("{}: {} is not a pack spec", (self.names)(np.layer), np.spec.display());
                self.say(&line);
                continue;
            };
            let base_rel = format!("Pack/Actor/{from}.pack.zs");
            let Some((base, _)) = self.served(&base_rel) else {
                self.count(np.layer).packs_failed += 1;
                let line = format!("{}: {name} copies {from}, which the game has no pack of", (self.names)(np.layer));
                self.say(&line);
                continue;
            };
            let made = {
                let step = &*self;
                let mut read = |rel: &str| -> Option<Vec<u8>> {
                    if let Some(actor) = rel.strip_prefix("pack:") {
                        return step.served(&format!("Pack/Actor/{actor}.pack.zs")).map(|(d, _)| d);
                    }
                    if rel.starts_with("schema:") || !rel_ok(rel) {
                        return None;
                    }
                    step.rom.host(&np.dir.join(rel), false)
                };
                crate::pack::make(&base, &spec, &mut read)
            };
            match made {
                Ok(pack) => {
                    let rel = format!("Pack/Actor/{name}.pack.zs");
                    let key = mix(mix_str(mix(SEED, b"longshot content pack 1"), &rel), &pack);
                    if self.serve(&rel, key, &pack) {
                        self.count(np.layer).packs += 1;
                        if crate::pack::skin(&spec).is_ok_and(|s| !s.textures.is_empty()) {
                            let line = format!(
                                "{}: {name}'s skin is passed over (not made by this Longshot yet): it looks as {from} does",
                                (self.names)(np.layer)
                            );
                            self.say(&line);
                        }
                    } else {
                        self.count(np.layer).packs_failed += 1;
                    }
                }
                Err(e) => {
                    self.count(np.layer).packs_failed += 1;
                    let line = format!("{}: the pack of {name} cannot be made: {e}", (self.names)(np.layer));
                    self.say(&line);
                }
            }
        }
    }
}

/// The patches applied with nothing said (a pack after the first that carries a member).
fn apply_quiet(base: &[u8], reads: &[&Read], parts: &Parts) -> Option<Vec<u8>> {
    let uses: Vec<PatchUse<'_>> = reads
        .iter()
        .map(|r| PatchUse { patch: &r.patch, layer: i32::try_from(parts.patches[r.file].layer).unwrap_or(i32::MAX) })
        .collect();
    let mut doc = Document::read(base).ok()?;
    let out = crate::patch::apply(&mut doc, &uses);
    if out.applied == 0 {
        return None;
    }
    doc.write().ok()
}

/// A path inside a stage's folder that stays inside it: parts between `/`, none empty, `.` or `..`, no `\` or `:`.
fn rel_ok(rel: &str) -> bool {
    !rel.is_empty() && !rel.contains(['\\', ':']) && rel.split('/').all(|p| !p.is_empty() && p != "." && p != "..")
}

/// The game's packs under `rel`: each `.pack.zs` file's path and size.
fn walk_packs(rom: &dyn Rom, rel: &str, depth: usize, out: &mut Vec<(String, u64)>) {
    if depth > PACK_DEPTH {
        return;
    }
    let Some(entries) = rom.game_list(rel) else { return };
    for (name, is_dir) in entries {
        let sub = format!("{rel}/{name}");
        if is_dir {
            walk_packs(rom, &sub, depth + 1, out);
        } else if name.to_ascii_lowercase().ends_with(".pack.zs") {
            let size = rom.game_size(&sub).unwrap_or(0);
            out.push((sub, size));
        }
    }
}

/// The merged-file step over the table being built (see the module's doc): every file made served in its place.
/// `cache_dir` is `modcache/`; `names` names a layer (its mod) for the log. Nothing is read when `parts` is empty.
pub fn merge(
    b: &mut Builder<'_>,
    parts: &Parts,
    rom: &dyn Rom,
    cache_dir: &Path,
    names: &dyn Fn(usize) -> String,
) -> Merged {
    if parts.is_empty() {
        return Merged::default();
    }
    let t0 = host_sys::time::now_ns();
    let mut step = Step {
        b,
        rom,
        files_dir: cache_dir.join(FILES_DIR),
        cache_dir,
        names,
        out: Merged::default(),
        lines: 0,
        carriers: None,
        puts: BTreeMap::new(),
    };
    step.members(parts);
    step.patches(parts);
    step.write_packs();
    step.new_packs(parts);
    let out = step.out;
    host_sys::log::info(&format!(
        "mods: merged files: {} served from modcache ({} written now), {} ms",
        out.served,
        out.written,
        (host_sys::time::now_ns() - t0) / 1_000_000
    ));
    out
}

#[cfg(test)]
mod tests {
    use std::cell::{Cell, RefCell};

    use super::*;
    use crate::byml::{Dict, Node};
    use crate::layers::Layers;
    use crate::text::{Encoding, Msbt};

    /// The game's files and the host's in memory (a `.zs` is kept decoded, as the stand-in host keeps it).
    #[derive(Default)]
    struct MemRom {
        game: BTreeMap<String, Vec<u8>>,
        host: RefCell<BTreeMap<PathBuf, Vec<u8>>>,
        writes: Cell<usize>,
    }

    impl MemRom {
        fn put(&self, path: &str, data: &[u8]) {
            self.host.borrow_mut().insert(PathBuf::from(path), data.to_vec());
        }
    }

    impl Rom for MemRom {
        fn game(&self, rel: &str) -> Option<Vec<u8>> {
            self.game.iter().find(|(k, _)| k.eq_ignore_ascii_case(rel)).map(|(_, v)| v.clone())
        }
        fn game_list(&self, rel: &str) -> Option<Vec<(String, bool)>> {
            let prefix = format!("{rel}/");
            let mut out: Vec<(String, bool)> = Vec::new();
            for k in self.game.keys() {
                let Some(rest) = k.strip_prefix(&prefix) else { continue };
                let (name, is_dir) = rest.split_once('/').map_or((rest, false), |(d, _)| (d, true));
                if !out.iter().any(|(n, _)| n == name) {
                    out.push((name.to_owned(), is_dir));
                }
            }
            (!out.is_empty()).then_some(out)
        }
        fn game_size(&self, rel: &str) -> Option<u64> {
            self.game(rel).map(|d| d.len() as u64)
        }
        fn host(&self, path: &Path, _zs: bool) -> Option<Vec<u8>> {
            self.host.borrow().get(path).cloned()
        }
        fn exists(&self, path: &Path) -> bool {
            self.host.borrow().contains_key(path)
        }
        fn write(&self, path: &Path, data: &[u8], _zs: bool) -> bool {
            self.writes.set(self.writes.get() + 1);
            self.host.borrow_mut().insert(path.to_owned(), data.to_vec());
            true
        }
    }

    fn byml(pairs: &[(&str, Node)]) -> Vec<u8> {
        let mut d = Dict::new();
        for (k, v) in pairs {
            d.insert(*k, v.clone());
        }
        Document { big_endian: false, version: 7, root: Some(Node::Dict(d)) }.write().unwrap()
    }

    fn field(data: &[u8], key: &str) -> Node {
        Document::read(data).unwrap().root.unwrap().get(key).unwrap().clone()
    }

    fn name(layer: usize) -> String {
        format!("mod{layer}")
    }

    fn patch(rom: &MemRom, parts: &mut Parts, layer: usize, file: &str, text: &str) {
        let host = format!("/mods/{layer}/{file}");
        rom.put(&host, text.as_bytes());
        parts.patches.push(PatchFile { layer, name: file.to_owned(), host: host.into() });
    }

    /// One merge over a new table: the bytes served at each path asked for (`None`: the game's own).
    fn run(rom: &MemRom, parts: &Parts, copies: &[(&str, usize, &str)], ask: &[&str]) -> Vec<Option<Vec<u8>>> {
        let layers = Layers::new();
        let mut b = layers.builder();
        for (rel, layer, host) in copies {
            b.add(&layers::key(rel), Path::new(host), rel, 1, 1, false, *layer);
        }
        merge(&mut b, parts, rom, Path::new("/g/modcache"), &name);
        ask.iter()
            .map(|rel| {
                let e = b.find(&layers::key(rel))?;
                e.made().map(|m| rom.host(m, false).unwrap())
            })
            .collect()
    }

    const OCTOROK: &str = "Param/Octorok.bgyml";

    fn rebalance_game() -> MemRom {
        let mut rom = MemRom::default();
        rom.game.insert(OCTOROK.into(), byml(&[("Life", Node::Int(4)), ("Speed", Node::Float(1.0))]));
        rom
    }

    #[test]
    fn a_rebalance_patch_changes_the_served_parameter_file_and_its_cache_is_reused() {
        let rom = rebalance_game();
        let mut parts = Parts::default();
        patch(
            &rom,
            &mut parts,
            1,
            "patches/o.json",
            r#"{"target": "Param/Octorok.bgyml", "ops": [{"op": "set", "path": "Life", "value": 12}]}"#,
        );
        let served = run(&rom, &parts, &[], &[OCTOROK]);
        let made = served[0].as_ref().expect("the patched file is served");
        assert_eq!(field(made, "Life"), Node::Int(12));
        assert_eq!(field(made, "Speed"), Node::Float(1.0), "the keys it does not name are the game's");
        assert_eq!(rom.writes.get(), 1);
        let again = run(&rom, &parts, &[], &[OCTOROK]);
        assert_eq!(again[0].as_deref(), Some(&made[..]));
        assert_eq!(rom.writes.get(), 1, "the same files make nothing again");
    }

    #[test]
    fn patches_apply_in_the_layers_order_and_a_whole_file_below_wins() {
        let rom = rebalance_game();
        let mut parts = Parts::default();
        patch(
            &rom,
            &mut parts,
            1,
            "patches/a.json",
            r#"{"target": "Param/Octorok.bgyml", "ops": [{"op": "set", "path": "Life", "value": 12}]}"#,
        );
        patch(
            &rom,
            &mut parts,
            2,
            "patches/b.json",
            r#"{"target": "Param/Octorok.bgyml", "ops": [{"op": "set", "path": "Life", "value": 14}, {"op": "set", "path": "Speed", "value": 2.5}]}"#,
        );
        let layers = Layers::new();
        let mut b = layers.builder();
        let out = merge(&mut b, &parts, &rom, Path::new("/g/modcache"), &name);
        let made = rom.host(b.find(&layers::key(OCTOROK)).unwrap().made().unwrap(), false).unwrap();
        assert_eq!(field(&made, "Life"), Node::Int(14), "the mod lower in the list wins");
        assert_eq!(out.counts[&1].conflict, "Both mod1 and mod2 set Octorok.bgyml's Life: mod2's is used");
        // (a third mod serves the whole file: the patches of the mods above it are not used)
        rom.put("/mods/3/romfs/Param/Octorok.bgyml", &byml(&[("Life", Node::Int(99))]));
        let served = run(&rom, &parts, &[(OCTOROK, 3, "/mods/3/romfs/Param/Octorok.bgyml")], &[OCTOROK]);
        assert_eq!(served[0], None, "its own copy is served as it is");
    }

    #[test]
    fn a_patch_of_a_pack_member_changes_it_in_every_pack_that_carries_it() {
        let member = "Component/EnemyParam/X.game__component__EnemyParam.bgyml";
        let param = byml(&[("Life", Node::Int(4))]);
        let other = byml(&[("Other", Node::Int(1))]);
        let mut rom = MemRom::default();
        let a = sarc::build(&[(member, &param), ("Actor/A.bgyml", &other)]).unwrap();
        let b = sarc::build(&[(member, &param)]).unwrap();
        let c = sarc::build(&[("Actor/C.bgyml", &other)]).unwrap();
        rom.game.insert("Pack/Actor/Enemy_A.pack.zs".into(), a);
        rom.game.insert("Pack/Actor/Enemy_B.pack.zs".into(), b);
        rom.game.insert("Pack/Actor/Obj_C.pack.zs".into(), c);
        let mut parts = Parts::default();
        let text = format!(r#"{{"target": "{member}", "ops": [{{"op": "set", "path": "Life", "value": 20}}]}}"#);
        patch(&rom, &mut parts, 1, "patches/x.json", &text);
        let packs = ["Pack/Actor/Enemy_A.pack.zs", "Pack/Actor/Enemy_B.pack.zs", "Pack/Actor/Obj_C.pack.zs"];
        let served = run(&rom, &parts, &[], &packs);
        for p in &served[..2] {
            let pack = p.as_ref().expect("a carrier is made again");
            let m = sarc::find(pack, member.as_bytes()).unwrap();
            assert_eq!(field(m[0], "Life"), Node::Int(20));
        }
        assert_eq!(served[2], None, "a pack that does not carry it is the game's");
        let record = rom.host(Path::new("/g/modcache/members.txt"), false).expect("the record is kept");
        assert!(String::from_utf8(record).unwrap().starts_with("longshot pack members 1\n"));
        // (the record is read at the next start: the packs are not looked into again)
        let writes = rom.writes.get();
        run(&rom, &parts, &[], &packs);
        assert_eq!(rom.writes.get(), writes);
    }

    #[test]
    fn a_member_file_goes_into_its_archive_and_the_carriers() {
        let member = "Component/Drop/Shared.bgyml";
        let mut rom = MemRom::default();
        let old = byml(&[("Drop", Node::Int(1))]);
        rom.game.insert("Pack/Actor/A.pack.zs".into(), sarc::build(&[(member, &old)]).unwrap());
        rom.game.insert("Pack/Actor/B.pack.zs".into(), sarc::build(&[(member, &old)]).unwrap());
        let new = byml(&[("Drop", Node::Int(7))]);
        rom.put("/mods/1/romfs/Pack/Actor/A.pack.zs/Component/Drop/Shared.bgyml", &new);
        let parts = Parts {
            members: vec![MemberFile {
                layer: 1,
                archive: "Pack/Actor/A.pack.zs".into(),
                member: member.into(),
                host: "/mods/1/romfs/Pack/Actor/A.pack.zs/Component/Drop/Shared.bgyml".into(),
            }],
            ..Parts::default()
        };
        let served = run(&rom, &parts, &[], &["Pack/Actor/A.pack.zs", "Pack/Actor/B.pack.zs"]);
        for p in served {
            let pack = p.expect("made");
            assert_eq!(sarc::find(&pack, member.as_bytes()).unwrap()[0], &new[..]);
        }
    }

    #[test]
    fn a_translation_patch_changes_the_served_text_archive() {
        let mals = "Mals/USen.Product.1.sarc.zs";
        let mut m = Msbt::new(Encoding::Utf16);
        m.set("Boots_Name", "Iron Boots", Tags::game()).unwrap();
        m.set("Boots_Caption", "Heavy.", Tags::game()).unwrap();
        let mut rom = MemRom::default();
        rom.game.insert(mals.into(), sarc::build(&[("ActorMsg/Item.msbt", &m.write().unwrap())]).unwrap());
        let mut parts = Parts::default();
        patch(
            &rom,
            &mut parts,
            1,
            "patches/fr.json",
            r#"{"target": "Mals/USen.Product.1.sarc.zs", "file": "ActorMsg/Item.msbt", "texts": [{"op": "set", "label": "Boots_Name", "text": "Bottes de fer"}]}"#,
        );
        let served = run(&rom, &parts, &[], &[mals]);
        let arc = served[0].as_ref().expect("the archive is made");
        let file = Msbt::read(sarc::find(arc, b"ActorMsg/Item.msbt").unwrap()[0]).unwrap();
        let text =
            |label: &[u8]| crate::text::tags::tagged_text(&file.get(label).unwrap().text, file.encoding, Tags::game());
        assert_eq!(text(b"Boots_Name"), "Bottes de fer");
        assert_eq!(text(b"Boots_Caption"), "Heavy.", "the labels it does not name are the game's");
    }

    #[test]
    fn a_bad_patch_is_counted_and_nothing_is_read_without_parts() {
        let rom = rebalance_game();
        let mut parts = Parts::default();
        patch(&rom, &mut parts, 1, "patches/bad.json", "{\"target\": 1}");
        let layers = Layers::new();
        let mut b = layers.builder();
        let out = merge(&mut b, &parts, &rom, Path::new("/g/modcache"), &name);
        assert_eq!((out.counts[&1].patch_files, out.counts[&1].patch_bad), (1, 1));
        let out = merge(&mut b, &Parts::default(), &rom, Path::new("/g/modcache"), &name);
        assert_eq!(out, Merged::default());
        assert_eq!(rom.writes.get(), 0);
    }
}
