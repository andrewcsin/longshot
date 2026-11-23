//! Every shader program in the game's archives, for the precompile before the first start: the game folder's
//! `longshot_shaders.bin`, which `gpu/vk/vk_shader.cpp` translates (it is made from the player's own game, and stays
//! on their PC).
//!
//! The walk: `Shader/` (`.bfsha` programs, and `ApplicationPackage`'s agl archives), `Layout2Shader/`, `Lib/` (agl, gsys
//! and terrain archives, agl's networks), `Movie/` (the movie upscaler's networks) and `Effect/` (particle sets, each a
//! BNSH inside a byml), SARCs opened and zstd unpacked on the way. A BNSH's variations are programs: which stages go
//! together. agl's shader archives (BAHS), its networks (NDSR) and the upscaler's (NDVE) are read each in its own way
//! (below). A stage is its control section (0xd8 bytes) and the code area it sizes, the bytes the game hands the GPU:
//! what the back end keys it by, so the same stage in two archives is one.
//!
//! After `tools/shader_census.py` of TotK Recomp (MIT), itself after MacNativeGames' `prepare_shader_seed.py` (MIT):
//! the BNSH layout and the walk of its variations.
//!
//! ```text
//! "HKSEED01", u32 programs, u32 stages; then the stages, each once:
//!     u64 key, u32 stage, u32 control bytes, u32 code bytes, control, code
//! then the programs: u32 count, u32 stage indices
//! ```
//!
//! A file or container this cannot read is said and skipped; the programs found before it in the same file stay.

use crate::romfs::Romfs;
use crate::zs::{Decoder, Dictionaries};
use build_core::Result;
use std::collections::{HashMap, HashSet};
use std::sync::Mutex;
use std::sync::atomic::{AtomicUsize, Ordering};

/// The shader list, in the game folder.
pub const FILE: &str = "longshot_shaders.bin";
/// The romfs folders the census walks.
pub const FOLDERS: [&str; 5] = ["Shader", "Layout2Shader", "Lib", "Movie", "Effect"];
const CONTROL_MAGIC: [u8; 4] = [0x34, 0x12, 0x76, 0x98];
/// The stages a variation's program points at (a 0 offset: none), as far as the structure reaches.
const SLOTS: [usize; 9] = [8, 16, 24, 32, 40, 48, 56, 64, 72];

/// One stage: its kind (the control's +0x56), its control section and its code.
type Stage = (u16, Vec<u8>, Vec<u8>);

/// A read past the data's end: the container is not one this reads.
#[derive(Debug)]
struct Short;

type Got<T> = std::result::Result<T, Short>;

fn u16_at(d: &[u8], at: usize) -> Got<u16> {
    Ok(u16::from_le_bytes(d.get(at..at + 2).ok_or(Short)?.try_into().map_err(|_| Short)?))
}

fn u32_at(d: &[u8], at: usize) -> Got<u32> {
    Ok(u32::from_le_bytes(d.get(at..at + 4).ok_or(Short)?.try_into().map_err(|_| Short)?))
}

fn i32_at(d: &[u8], at: usize) -> Got<i32> {
    Ok(u32_at(d, at)? as i32)
}

fn u64_at(d: &[u8], at: usize) -> Got<u64> {
    Ok(u64::from_le_bytes(d.get(at..at + 8).ok_or(Short)?.try_into().map_err(|_| Short)?))
}

/// `d[a..b]`, clamped to `d` as Python's slices are.
fn slice(d: &[u8], a: usize, b: usize) -> &[u8] {
    let a = a.min(d.len());
    &d[a..b.clamp(a, d.len())]
}

/// Each place `needle` is in `hay`, not overlapping (as `re.finditer`).
fn find_all(hay: &[u8], needle: &[u8]) -> Vec<usize> {
    let mut out = Vec::new();
    let mut at = 0;
    while at + needle.len() <= hay.len() {
        match hay[at..].windows(needle.len()).position(|w| w == needle) {
            Some(i) => {
                out.push(at + i);
                at += i + needle.len().max(1);
            }
            None => break,
        }
    }
    out
}

/// Each variation of a BNSH (its offsets are its own) as its stages.
fn bnsh_programs(data: &[u8], out: &mut Vec<Vec<Stage>>) -> Got<()> {
    if data.get(..4) != Some(b"BNSH") || data.get(12..14) != Some(&[0xFF, 0xFE]) || data.get(96..100) != Some(b"grsc") {
        return Err(Short);
    }
    let size = u32_at(data, 28)? as usize;
    let data = slice(data, 0, size);
    let (count, variations) = (u32_at(data, 124)? as usize, u64_at(data, 128)? as usize);
    for i in 0..count {
        let program = u64_at(data, variations + i * 64 + 16)? as usize;
        if program == 0 || program + 80 > size {
            continue;
        }
        let mut stages = Vec::new();
        for rel in SLOTS {
            let offset = u64_at(data, program + rel)? as usize;
            if offset == 0 || offset + 32 > size {
                continue;
            }
            let (control_off, code_off) = (u64_at(data, offset + 8)? as usize, u64_at(data, offset + 16)? as usize);
            let (code_size, control_size) = (u32_at(data, offset + 24)? as usize, u32_at(data, offset + 28)? as usize);
            if !(0x60..=0x1000).contains(&control_size)
                || control_off + control_size > size
                || code_off + code_size > size
            {
                continue;
            }
            let control = slice(data, control_off, control_off + control_size);
            if control.get(..4) != Some(&CONTROL_MAGIC) {
                continue;
            }
            let stage = u16_at(control, 0x56)?;
            stages.push((stage, control.to_vec(), slice(data, code_off, code_off + code_size).to_vec()));
        }
        if !stages.is_empty() {
            out.push(stages);
        }
    }
    Ok(())
}

/// The 0xd8-byte NVN2 control section at `c`, and its code area's size (+0x44).
fn control_at(data: &[u8], c: usize) -> Option<(&[u8], usize)> {
    let control = data.get(c..c + 0xd8)?;
    if control[..4] != CONTROL_MAGIC || u16::from_le_bytes([control[0x56], control[0x57]]) > 7 {
        return None;
    }
    Some((control, u32::from_le_bytes(control[0x44..0x48].try_into().ok()?) as usize))
}

fn stage(control: &[u8], code: &[u8]) -> Stage {
    (u16::from_le_bytes([control[0x56], control[0x57]]), control.to_vec(), code.to_vec())
}

/// agl's shader archive (`.sharcb`, magic BAHS). Header +0x14 u32 the data start, +0x18 the code blob's size, +0x1c its
/// start. At data +0x150: u32 the program table (from there), u32 the stage count; the stages follow from data +0x158,
/// each {u32 bytes to the next, u32 kind, u32, u32, u64 its code area's offset in the blob, u32 control bytes, s32 its
/// control section from there}. The program table: u32 bytes, u32 programs, each {u32 bytes, u32 name bytes, u32 its
/// kinds (a bit each), u32 its first stage, name, options}; a program's variations are its run of stages up to the
/// next program's first, one stage of each of its kinds per variation.
fn bahs_programs(data: &[u8], out: &mut Vec<Vec<Stage>>) -> Got<()> {
    let (base, blob) = (u32_at(data, 0x14)? as usize, u32_at(data, 0x1c)? as usize);
    let (table, count) = (u32_at(data, base + 0x150)? as usize, u32_at(data, base + 0x154)? as usize);
    let mut at = base + 0x158;
    let mut stages = Vec::with_capacity(count.min(1 << 16));
    for _ in 0..count {
        let step = u32_at(data, at)? as usize;
        if step < 32 {
            return Err(Short);
        }
        let offset = u64_at(data, at + 16)? as usize;
        let rel = i32_at(data, at + 28)? as isize;
        let c = (at as isize + 16 + rel).max(0) as usize;
        let (control, end) = control_at(data, c).ok_or(Short)?;
        if blob + offset + end > data.len() {
            return Err(Short);
        }
        stages.push(stage(control, &data[blob + offset..blob + offset + end]));
        at += step;
    }
    let table = table + base + 0x150;
    let mut at = table + 8;
    let mut heads = Vec::new();
    for _ in 0..u32_at(data, table + 4)? {
        let (size, kinds, first) = (u32_at(data, at)? as usize, u32_at(data, at + 8)?, u32_at(data, at + 12)? as usize);
        heads.push((first, kinds.count_ones() as usize));
        at += size;
    }
    heads.sort();
    for (i, &(first, width)) in heads.iter().enumerate() {
        let last = heads.get(i + 1).map_or(count, |h| h.0);
        let mut v = first;
        while v < last {
            out.push(stages[v.min(stages.len())..(v + width).min(stages.len())].to_vec());
            v += width.max(1);
        }
    }
    Ok(())
}

/// agl's networks (`agl_ndsr*.pck`, magic NDSR; also inside NDVE at +0x28): u32 +0x0c the item count, from +0x14 each
/// item {u32 offset from the NDSR, u32 bytes << 4 | type}. Types 0 / 3 / 6 are a vertex / fragment / compute control
/// section, the item after each (1 / 4 / 7) its code; a vertex and the fragment after it are a program, a compute
/// stage is one alone.
fn ndsr_programs(data: &[u8], base: usize, out: &mut Vec<Vec<Stage>>) -> Got<()> {
    let n = u32_at(data, base + 0x0c)? as usize;
    let mut items = Vec::with_capacity(n.min(1 << 16));
    for i in 0..n {
        items.push((u32_at(data, base + 0x14 + 8 * i)? as usize, u32_at(data, base + 0x18 + 8 * i)?));
    }
    let mut graphics: Vec<Stage> = Vec::new();
    for w in items.windows(2) {
        let ((c, ct), (x, xt)) = (w[0], w[1]);
        if ![0, 3, 6].contains(&(ct & 15)) || xt & 15 != (ct & 15) + 1 {
            continue;
        }
        let Some((control, end)) = control_at(data, base + c) else { continue };
        if base + x + end > data.len() {
            continue;
        }
        let s = stage(control, &data[base + x..base + x + end]);
        match ct & 15 {
            6 => out.push(vec![s]),
            0 => {
                if !graphics.is_empty() {
                    out.push(std::mem::take(&mut graphics));
                }
                graphics = vec![s];
            }
            _ if !graphics.is_empty() => graphics.push(s),
            _ => {}
        }
    }
    if !graphics.is_empty() {
        out.push(graphics);
    }
    Ok(())
}

/// The movie upscaler's networks (`Movie/Ndve`, magic NDVE): an NDSR at +0x28, then tables {u32 stages, u32 blobs,
/// blobs x {u32 offset, u32 bytes}, stages x {u32 control section from the table, u32 code from the control, u32 code
/// bytes, u32 0}}. Each control's entry is found from its code bytes (the pair "bytes, 0") and checked against its
/// table's header.
fn ndve_programs(data: &[u8], out: &mut Vec<Vec<Stage>>) -> Got<()> {
    if data.get(0x28..0x2c) == Some(b"NDSR") {
        ndsr_programs(data, 0x28, out)?;
    }
    for c in find_all(data, &CONTROL_MAGIC) {
        let Some((control, end)) = control_at(data, c) else { continue };
        let mut pair = (end as u32).to_le_bytes().to_vec();
        pair.extend_from_slice(&[0; 4]);
        for e in find_all(data, &pair) {
            let Some(entry) = e.checked_sub(8) else { continue };
            if entry % 4 != 0 {
                continue;
            }
            let (to_control, to_code) = (u32_at(data, entry)? as usize, u32_at(data, entry + 4)? as usize);
            if to_control == 0 || to_control > c || (c - to_control) % 4 != 0 || c + to_code + end > data.len() {
                continue;
            }
            let table = c - to_control;
            let (n, blobs) = (u32_at(data, table)? as usize, u32_at(data, table + 4)? as usize);
            let first = table + 8 + 8 * blobs;
            if 0 < n && n < 256 && blobs < 16 && entry >= first && (entry - first) % 16 == 0 && (entry - first) / 16 < n
            {
                out.push(vec![stage(control, &data[c + to_code..c + to_code + end])]);
                break;
            }
        }
    }
    Ok(())
}

/// Each BNSH inside the data (`.bfsha`, and Effect's particle sets: a BNSH inside a byml).
fn bnsh_all(data: &[u8], out: &mut Vec<Vec<Stage>>) -> Got<()> {
    for at in find_all(data, b"BNSH") {
        if data.get(at + 96..at + 100) == Some(b"grsc") {
            let size = u32_at(data, at + 28)? as usize;
            bnsh_programs(slice(data, at, at + size), out)?;
        }
    }
    Ok(())
}

/// One container's programs, all of them or none (a container this cannot read is skipped whole).
fn programs_in(data: &[u8]) -> Got<Vec<Vec<Stage>>> {
    let mut out = Vec::new();
    match data.get(..4) {
        Some(b"BAHS") => bahs_programs(data, &mut out)?,
        Some(b"NDSR") => ndsr_programs(data, 0, &mut out)?,
        Some(b"NDVE") => ndve_programs(data, &mut out)?,
        _ => bnsh_all(data, &mut out)?,
    }
    Ok(out)
}

/// The files of a SARC as the census reads them (the data start at +0x0c, the count at +0x1a, the table at +0x20).
fn sarc_files(data: &[u8]) -> Got<Vec<&[u8]>> {
    let start = u32_at(data, 0x0c)? as usize;
    let count = usize::from(u16_at(data, 0x1a)?);
    let mut out = Vec::with_capacity(count);
    for k in 0..count {
        let (st, end) = (u32_at(data, 0x28 + k * 16)? as usize, u32_at(data, 0x2c + k * 16)? as usize);
        out.push(slice(data, start + st, start + end));
    }
    Ok(out)
}

/// The containers of a file: itself, or each file when it is an archive (unpacked on the way), each handed to `f`.
/// Stops at the first file that does not unpack.
fn blobs(data: Vec<u8>, decoder: &mut Decoder, f: &mut dyn FnMut(&[u8])) -> std::result::Result<(), String> {
    if !data.starts_with(b"SARC") {
        f(&data);
        return Ok(());
    }
    let inner = sarc_files(&data).map_err(|_| "a SARC cut short".to_string())?;
    for file in inner {
        let file = decoder.unpack(file, "a file of the archive").map_err(|_| "no dictionary fits".to_string())?;
        blobs(file, decoder, f)?;
    }
    Ok(())
}

/// The files the census reads, in its order: each folder of [`FOLDERS`] walked by name, a folder's files before its
/// folders, its `.zs`, `.bfsha`, `.sarc` and `.pck` files.
pub fn archives(romfs: &dyn Romfs) -> Result<Vec<String>> {
    let mut out = Vec::new();
    for folder in FOLDERS {
        let mut files: Vec<String> = romfs
            .files_under(folder)?
            .into_iter()
            .filter(|f| {
                let n = f.rsplit('/').next().unwrap_or_default();
                n.ends_with(".zs") || [".bfsha", ".sarc", ".pck"].iter().any(|s| n.contains(s))
            })
            .collect();
        files.sort_by(|a, b| walk_order(a, b));
        out.extend(files);
    }
    Ok(out)
}

/// The order a walk of the folders meets two files in: by name, but a folder's own files before what is in its
/// folders.
fn walk_order(a: &str, b: &str) -> std::cmp::Ordering {
    let (pa, pb): (Vec<&str>, Vec<&str>) = (a.split('/').collect(), b.split('/').collect());
    for i in 0..pa.len().min(pb.len()) {
        if pa[i] != pb[i] {
            let (fa, fb) = (i + 1 == pa.len(), i + 1 == pb.len());
            return fb.cmp(&fa).then(pa[i].cmp(pb[i]));
        }
    }
    pa.len().cmp(&pb.len())
}

/// What the census found.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Census {
    /// The stages, each once: (key, stage, control, code).
    pub stages: Vec<(u64, u16, Vec<u8>, Vec<u8>)>,
    /// The programs, each once: their stages' indices, sorted.
    pub programs: Vec<Vec<u32>>,
    /// The files and containers skipped, each with why.
    pub skipped: Vec<String>,
}

impl Census {
    /// The list's bytes.
    pub fn bytes(&self) -> Vec<u8> {
        let mut out = b"HKSEED01".to_vec();
        out.extend_from_slice(&(self.programs.len() as u32).to_le_bytes());
        out.extend_from_slice(&(self.stages.len() as u32).to_le_bytes());
        for (key, stage, control, code) in &self.stages {
            out.extend_from_slice(&key.to_le_bytes());
            out.extend_from_slice(&u32::from(*stage).to_le_bytes());
            out.extend_from_slice(&(control.len() as u32).to_le_bytes());
            out.extend_from_slice(&(code.len() as u32).to_le_bytes());
            out.extend_from_slice(control);
            out.extend_from_slice(code);
        }
        for ids in &self.programs {
            out.extend_from_slice(&(ids.len() as u32).to_le_bytes());
            for i in ids {
                out.extend_from_slice(&i.to_le_bytes());
            }
        }
        out
    }
}

/// One file's programs and what of it was skipped.
type FileFound = (Vec<Vec<Stage>>, Vec<String>);

/// One file's programs (and what was skipped), in its containers' order.
fn file_programs(romfs: &dyn Romfs, rel: &str, decoder: &mut Decoder) -> FileFound {
    let name = rel.rsplit('/').next().unwrap_or_default().to_string();
    let (mut found, mut skipped) = (Vec::new(), Vec::new());
    let data = match romfs.read(rel) {
        Ok(d) => d,
        Err(e) => return (found, vec![format!("{name} skipped: {e}")]),
    };
    let data = match decoder.unpack(&data, &name) {
        Ok(d) => d,
        Err(_) => return (found, vec![format!("{name} skipped: no dictionary fits")]),
    };
    let mut k = 0;
    let walked = blobs(data, decoder, &mut |blob| {
        match programs_in(blob) {
            Ok(p) => found.extend(p),
            Err(Short) => {
                skipped.push(format!("{name} container {k} {:?} skipped", String::from_utf8_lossy(slice(blob, 0, 4))))
            }
        }
        k += 1;
    });
    if let Err(e) = walked {
        skipped.push(format!("{name} skipped: {e}"));
    }
    (found, skipped)
}

/// The census of `romfs`, its files read by `jobs` workers (the list is the same for any number).
pub fn census(romfs: &dyn Romfs, jobs: usize, progress: &(dyn Fn(f64) + Sync)) -> Result<Census> {
    let dicts = Dictionaries::load(romfs)?;
    let paths = archives(romfs)?;
    let results: Vec<Mutex<Option<FileFound>>> = paths.iter().map(|_| Mutex::new(None)).collect();
    let next = AtomicUsize::new(0);
    let done = AtomicUsize::new(0);
    std::thread::scope(|s| {
        for _ in 0..jobs.clamp(1, paths.len().max(1)) {
            s.spawn(|| {
                let mut decoder = dicts.decoder();
                loop {
                    let i = next.fetch_add(1, Ordering::SeqCst);
                    let Some(path) = paths.get(i) else { break };
                    let got = file_programs(romfs, path, &mut decoder);
                    *results[i].lock().unwrap_or_else(|p| p.into_inner()) = Some(got);
                    progress(done.fetch_add(1, Ordering::SeqCst) as f64 / paths.len() as f64);
                }
            });
        }
    });
    let mut out = Census::default();
    let mut index: HashMap<u64, u32> = HashMap::new();
    let mut seen: HashSet<Vec<u32>> = HashSet::new();
    for slot in results {
        let (found, skipped) = slot.into_inner().unwrap_or_else(|p| p.into_inner()).unwrap_or_default();
        out.skipped.extend(skipped);
        for stages in found {
            let mut ids = Vec::with_capacity(stages.len());
            for (stage, mut control, mut code) in stages {
                // (what the back end reads of a stage: the 0xd8 control bytes and the code area they size)
                let end = u32::from_le_bytes(control[0x44..0x48].try_into().expect("a control section")) as usize;
                control.truncate(0xd8);
                if end <= code.len() {
                    code.truncate(end);
                }
                let mut h = sha1_smol::Sha1::new();
                h.update(&control);
                h.update(&code);
                let key = u64::from_le_bytes(h.digest().bytes()[..8].try_into().expect("8 bytes"));
                let id = *index.entry(key).or_insert_with(|| {
                    out.stages.push((key, stage, control, code));
                    (out.stages.len() - 1) as u32
                });
                ids.push(id);
            }
            ids.sort_unstable();
            ids.dedup();
            if seen.insert(ids.clone()) {
                out.programs.push(ids);
            }
        }
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn control(stage: u16, code_bytes: u32) -> Vec<u8> {
        let mut c = vec![0u8; 0xd8];
        c[..4].copy_from_slice(&CONTROL_MAGIC);
        c[0x44..0x48].copy_from_slice(&code_bytes.to_le_bytes());
        c[0x56..0x58].copy_from_slice(&stage.to_le_bytes());
        c
    }

    /// An NDSR of a vertex and a fragment stage and a compute stage.
    fn ndsr() -> Vec<u8> {
        let mut d = b"NDSR".to_vec();
        d.resize(0x0c, 0);
        d.extend_from_slice(&6u32.to_le_bytes());
        d.resize(0x14 + 8 * 6, 0);
        let mut items = Vec::new();
        for (ty, stage, code) in [(0u32, 0u16, b"vvvv"), (3, 1, b"ffff"), (6, 5, b"cccc")] {
            let c = d.len();
            d.extend_from_slice(&control(stage, 4));
            let x = d.len();
            d.extend_from_slice(code);
            items.push((c as u32, ty));
            items.push((x as u32, ty + 1));
        }
        for (i, (at, ty)) in items.into_iter().enumerate() {
            d[0x14 + 8 * i..0x18 + 8 * i].copy_from_slice(&at.to_le_bytes());
            d[0x18 + 8 * i..0x1c + 8 * i].copy_from_slice(&(4 << 4 | ty).to_le_bytes());
        }
        d
    }

    #[test]
    fn an_ndsr_holds_a_graphics_program_and_a_compute_one() {
        let p = programs_in(&ndsr()).unwrap();
        assert_eq!(p.len(), 2);
        assert_eq!(p[0].len(), 1, "the compute stage comes first, alone");
        assert_eq!(p[0][0].2, b"cccc");
        assert_eq!(p[1].iter().map(|s| s.0).collect::<Vec<_>>(), [0, 1]);
    }

    #[test]
    fn the_same_stage_twice_is_one_and_the_list_is_the_same_each_time() {
        let d = std::env::temp_dir().join(format!("build-assets-census-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("Lib/agl")).unwrap();
        std::fs::create_dir_all(d.join("Pack")).unwrap();
        std::fs::write(d.join("Pack/ZsDic.pack.zs"), crate::zs::compress(&crate::sarc::tests::build(&[]))).unwrap();
        std::fs::write(d.join("Lib/agl/a.pck"), ndsr()).unwrap();
        std::fs::write(d.join("Lib/agl/b.pck.zs"), crate::zs::compress(&ndsr())).unwrap();
        std::fs::write(d.join("Lib/agl/c.pck"), b"BAHSshort").unwrap();
        let romfs = crate::romfs::Folder::new(&d).unwrap();
        let one = census(&romfs, 1, &|_| {}).unwrap();
        let three = census(&romfs, 3, &|_| {}).unwrap();
        assert_eq!(one, three);
        assert_eq!(one.stages.len(), 3);
        assert_eq!(one.programs.len(), 2);
        assert_eq!(one.skipped.len(), 1, "the BAHS cut short");
        let bytes = one.bytes();
        assert!(bytes.starts_with(b"HKSEED01"));
        assert_eq!(&bytes[8..16], &[2, 0, 0, 0, 3, 0, 0, 0]);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_folder_s_files_come_before_its_folders() {
        let mut v = vec!["Lib/a/x.zs", "Lib/b.zs", "Lib/a.zs", "Lib/c/d/e.zs", "Lib/c/a.zs"];
        v.sort_by(|a, b| walk_order(a, b));
        assert_eq!(v, ["Lib/a.zs", "Lib/b.zs", "Lib/a/x.zs", "Lib/c/a.zs", "Lib/c/d/e.zs"]);
    }

    #[test]
    fn matches_do_not_overlap() {
        assert_eq!(find_all(&[0; 9], &[0; 4]), [0, 4]);
        assert_eq!(find_all(b"abcabc", b"bc"), [1, 4]);
    }
}
