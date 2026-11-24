//! The unsafe tier's raw access (memory.c): `longshot/memory`, the running game's memory by guest address, and
//! `longshot/romfs`, the game's files as it is served them.
//!
//! Every range is checked at the call against the host's map ([`GameMemory`]): wholly inside one part, never across
//! two. Longshot's own objects and anything unmapped are refused (`MemoryError` "system", "unmapped"), never faulted.
//! Reads copy at the call. Writes to the game's code or read-only data are refused ("code", "readOnly"); one that
//! passes is copied, queued, and made after `update` in the order of the calls, checked again then, and journaled with
//! the bytes it replaced so turning the mod off puts them back.
//!
//! System mods (the cheats) write at once and in order through [`Services::memory_write_now`], journaled the same.

use game_sites::MainThread;

use crate::bindings::{MemoryApi, MemoryKind, MemoryRegion, RomfsApi, RomfsRead};
use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult, ErrorClass};
use crate::journal::Write;
use crate::value::INT_MAX;

use super::Services;
use super::host::MemPart;

/// The most bytes one read or write takes.
pub const READ_MAX: i64 = 65_536;
/// A mod's writes a frame.
pub const WRITES: usize = 64;
/// Their bytes.
pub const WRITE_BYTES: usize = 256 << 10;
/// Every mod's writes queued together.
pub const QUEUE: usize = 512;
/// The most bytes one RomFS read takes.
pub const ROMFS_MAX: usize = 4 << 20;

struct Queued {
    owner: ModId,
    addr: u64,
    data: Vec<u8>,
}

/// The memory service's state: the frame's queued writes, each mod's count of writes made.
#[derive(Default)]
pub(crate) struct MemoryService {
    queue: Vec<Queued>,
    made: std::collections::BTreeMap<ModId, u64>,
}

fn refuse(addr: u64, n: u64, reason: &str, what: &str) -> ApiError {
    ApiError::new(ErrorClass::Memory, format!("0x{addr:x}..0x{:x} {what}", addr.wrapping_add(n)))
        .with_field(0, format!("0x{addr:x}"))
        .with_field(1, reason)
}

/// A RomFS path as the game names its files: parts of UTF-8 text between single `/`, none `.`, `..` or empty, no `\`,
/// `:` or control character, at most 512 bytes.
#[must_use]
pub fn romfs_path_ok(p: &str) -> bool {
    !p.is_empty()
        && p.len() <= 512
        && p.split('/').all(|part| !part.is_empty() && part != "." && part != "..")
        && !p.chars().any(|c| c < ' ' || c == '\u{7f}' || c == '\\' || c == ':')
}

impl Services {
    /// The part a range is in, refused unless a mod may read (or write) it.
    fn memory_check(&self, address: i64, length: i64, write: bool) -> ApiResult<MemPart> {
        if address < 0 {
            return Err(ApiError::argument(format!("address {address} is not a guest address (0 or more)")));
        }
        if !(1..=READ_MAX).contains(&length) {
            return Err(ApiError::argument(format!(
                "{} {length} bytes: 1 to {READ_MAX} at once",
                if write { "writes" } else { "reads" }
            )));
        }
        let (a, n) = (address as u64, length as u64);
        let part = self.hosts().memory.map_or(MemPart::Unmapped, |m| m.part(a, n));
        match part {
            MemPart::Unmapped => Err(refuse(
                a,
                n,
                "unmapped",
                "is not memory the game was given in one piece (memory.regions() lists it)",
            )),
            MemPart::System => Err(refuse(a, n, "system", "is Longshot's own memory, not the game's")),
            MemPart::Code if write => Err(refuse(
                a,
                n,
                "code",
                "is the game's code: it is compiled ahead of time, so writing it changes nothing that runs (an ExeFS patch or a site of the mod's sites.toml is the way)",
            )),
            MemPart::ReadOnly if write => Err(refuse(a, n, "readOnly", "is the game's read-only data")),
            p => Ok(p),
        }
    }

    /// A write made now, in order, for a system mod (the cheats' VM: a read after it sees it): checked as `memory.write`
    /// checks it, journaled with the bytes it replaced.
    pub fn memory_write_now(&self, main: &MainThread, id: &ModId, address: u64, data: &[u8]) -> ApiResult<()> {
        let len = i64::try_from(data.len()).unwrap_or(i64::MAX);
        self.memory_check(i64::try_from(address).unwrap_or(-1), len, true)?;
        let Some(m) = self.hosts().memory else {
            return Err(refuse(address, data.len() as u64, "unmapped", "is not mapped"));
        };
        let mut was = vec![0; data.len()];
        let had = m.copy_out(address, &mut was);
        if !m.copy_in(address, data) {
            return Err(refuse(address, data.len() as u64, "unmapped", "has pages with no memory behind them now"));
        }
        if had {
            self.journal.borrow_mut().write(main, id, Write::Memory { addr: address, was, now: data.to_vec() });
        }
        Ok(())
    }

    /// The bytes at a guest address read now, for a system mod (checked as `memory.read` checks them).
    pub fn memory_read_now(&self, address: u64, out: &mut [u8]) -> ApiResult<()> {
        let len = i64::try_from(out.len()).unwrap_or(i64::MAX);
        self.memory_check(i64::try_from(address).unwrap_or(-1), len, false)?;
        let ok = self.hosts().memory.is_some_and(|m| m.copy_out(address, out));
        if ok {
            Ok(())
        } else {
            Err(refuse(address, out.len() as u64, "unmapped", "has pages with no memory behind them now"))
        }
    }

    /// After `update`, with the flags' writes: the queued writes made in the order of the calls, each checked again.
    pub(crate) fn memory_step(&mut self, main: &MainThread) {
        let queue = std::mem::take(&mut self.memory.get_mut().queue);
        let Some(mem) = self.hosts().memory else { return };
        for w in queue {
            if !self.runs(&w.owner) {
                continue;
            }
            let p = mem.part(w.addr, w.data.len() as u64);
            if !matches!(p, MemPart::Data | MemPart::Heap | MemPart::Region) {
                host_sys::log::warn(&format!(
                    "mod runtime: {}: its write of {} bytes at 0x{:x} is dropped: the range is {} now",
                    w.owner,
                    w.data.len(),
                    w.addr,
                    p.name()
                ));
                continue;
            }
            let mut was = vec![0; w.data.len()];
            let had = mem.copy_out(w.addr, &mut was);
            if !mem.copy_in(w.addr, &w.data) {
                host_sys::log::warn(&format!(
                    "mod runtime: {}: its write of {} bytes at 0x{:x} is dropped: a page of it has no memory behind it now",
                    w.owner,
                    w.data.len(),
                    w.addr
                ));
                continue;
            }
            if had {
                self.journal.get_mut().write(main, &w.owner, Write::Memory { addr: w.addr, was, now: w.data.clone() });
            }
            let n = self.memory.get_mut().made.entry(w.owner.clone()).or_default();
            let line =
                format!("mod runtime: {} changed the game's memory: {} bytes at 0x{:x}", w.owner, w.data.len(), w.addr);
            if *n == 0 {
                host_sys::log::info(&line)
            } else {
                host_sys::log::debug(&line)
            }
            *n += 1;
        }
    }

    /// A stopped mod's queued writes dropped.
    pub(crate) fn memory_gone(&self, id: &ModId) {
        self.memory.borrow_mut().queue.retain(|w| &w.owner != id);
    }

    /// The file the game is served for a RomFS path, read from `offset`, at most `want` bytes; `Ok(None)` for none.
    fn romfs_bytes(&self, path: &str, offset: u64, want: Option<usize>) -> ApiResult<Option<Vec<u8>>> {
        if let Some(host) = self.hosts().files.and_then(|f| f.served(path)) {
            use std::io::{Read, Seek, SeekFrom};
            let Ok(mut f) = std::fs::File::open(&host) else { return Ok(None) };
            let size = f.metadata().map_or(0, |m| m.len());
            let left = size.saturating_sub(offset);
            if want.is_none() && left > ROMFS_MAX as u64 {
                return Err(ApiError::limit(format!(
                    "{path:?} is {size} bytes, more than the {ROMFS_MAX} a read takes: read it in parts (offset, length)"
                )));
            }
            let n = left.min(want.unwrap_or(ROMFS_MAX) as u64) as usize;
            let mut buf = vec![0; n];
            if n > 0 && (f.seek(SeekFrom::Start(offset)).is_err() || f.read_exact(&mut buf).is_err()) {
                return Err(ApiError::limit(format!("{path:?} could not be read whole")));
            }
            return Ok(Some(buf));
        }
        // (the host's own index, without the mods' layers: the part asked read, never the whole file)
        let Some(size) = host_sys::romfs::stat(path) else { return Ok(None) };
        let left = size.saturating_sub(offset);
        if want.is_none() && left > ROMFS_MAX as u64 {
            return Err(ApiError::limit(format!(
                "{path:?} is {size} bytes, more than the {ROMFS_MAX} a read takes: read it in parts (offset, length)"
            )));
        }
        let n = usize::try_from(left).unwrap_or(usize::MAX).min(want.unwrap_or(ROMFS_MAX));
        let part = host_sys::romfs::read_at(path, offset, n)
            .ok_or_else(|| ApiError::limit(format!("{path:?} could not be read whole")))?;
        Ok(Some(part))
    }
}

impl MemoryApi for Services {
    fn read(&self, _cx: &mut CallCx<'_>, address: i64, length: i64) -> ApiResult<Vec<u8>> {
        self.memory_check(address, length, false)?;
        let mut buf = vec![0; length as usize];
        let ok = self.hosts().memory.is_some_and(|m| m.copy_out(address as u64, &mut buf));
        if !ok {
            return Err(refuse(
                address as u64,
                length as u64,
                "unmapped",
                "has pages with no memory behind them now (the game has not used them, or gave them back)",
            ));
        }
        Ok(buf)
    }

    fn write(&self, cx: &mut CallCx<'_>, address: i64, data: &[u8]) -> ApiResult<()> {
        self.memory_check(address, i64::try_from(data.len()).unwrap_or(i64::MAX), true)?;
        let mut m = self.memory.borrow_mut();
        let (writes, bytes) =
            m.queue.iter().filter(|w| &w.owner == cx.mod_id).fold((0, 0), |(n, b), w| (n + 1, b + w.data.len()));
        if writes >= WRITES || bytes + data.len() > WRITE_BYTES || m.queue.len() >= QUEUE {
            return Err(ApiError::limit(format!(
                "a mod writes at most {WRITES} times and {} KB a frame (this frame's are made after update)",
                WRITE_BYTES >> 10
            )));
        }
        m.queue.push(Queued { owner: cx.mod_id.clone(), addr: address as u64, data: data.to_vec() });
        Ok(())
    }

    fn regions(&self, _cx: &mut CallCx<'_>) -> ApiResult<Vec<MemoryRegion>> {
        let Some(m) = self.hosts().memory else { return Ok(Vec::new()) };
        let max = INT_MAX as u64;
        Ok(m.parts()
            .into_iter()
            .filter_map(|(start, size, p)| {
                let kind = match p {
                    MemPart::Code => MemoryKind::Code,
                    MemPart::ReadOnly => MemoryKind::ReadOnly,
                    MemPart::Data => MemoryKind::Data,
                    MemPart::Heap => MemoryKind::Heap,
                    MemPart::Region => MemoryKind::Region,
                    // (Longshot's own: never listed)
                    MemPart::System | MemPart::Unmapped => return None,
                };
                (size != 0 && start <= max && size <= max).then_some(MemoryRegion {
                    start: start as i64,
                    size: size as i64,
                    kind,
                    writable: !matches!(kind, MemoryKind::Code | MemoryKind::ReadOnly),
                })
            })
            .take(4096)
            .collect())
    }
}

impl RomfsApi for Services {
    fn read(&self, _cx: &mut CallCx<'_>, path: &str, options: &RomfsRead) -> ApiResult<Vec<u8>> {
        if !romfs_path_ok(path) {
            let shown: String = path.chars().take(200).collect();
            return Err(ApiError::argument(format!(
                "{shown:?} is not a RomFS path (folders joined by '/', no leading '/', no '.' or '..')"
            )));
        }
        let offset = options.offset.unwrap_or(0);
        let want = options.length;
        if offset < 0 || want.is_some_and(|w| w < 0) {
            return Err(ApiError::argument("offset and length are 0 or more"));
        }
        if want.is_some_and(|w| w > ROMFS_MAX as i64) {
            return Err(ApiError::limit(
                "at most 4194304 bytes a read (4 MiB): read a larger file in parts, with offset",
            ));
        }
        self.romfs_bytes(path, offset as u64, want.map(|w| w as usize))?
            .ok_or_else(|| ApiError::new(ErrorClass::UnknownName, format!("the game is served no file {path:?}")))
    }

    fn size(&self, _cx: &mut CallCx<'_>, path: &str) -> ApiResult<Option<i64>> {
        if !romfs_path_ok(path) {
            return Err(ApiError::argument(format!(
                "{path:?} is not a RomFS path (folders joined by '/', no leading '/', no '.' or '..')"
            )));
        }
        if let Some(host) = self.hosts().files.and_then(|f| f.served(path)) {
            return Ok(std::fs::metadata(host).ok().map(|m| i64::try_from(m.len()).unwrap_or(i64::MAX)));
        }
        Ok(host_sys::romfs::stat(path).map(|s| i64::try_from(s).unwrap_or(i64::MAX)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn romfs_paths_are_the_games_names() {
        assert!(romfs_path_ok("Actor/Pack/Obj.pack.zs"));
        for bad in ["", "/a", "a/", "a//b", "a/../b", "a\\b", "c:/x", "a/./b"] {
            assert!(!romfs_path_ok(bad), "{bad}");
        }
    }

    #[test]
    fn a_ranged_romfs_read_gives_its_part() {
        host_sys::fake::reset();
        let bytes: Vec<u8> = (0..100).collect();
        host_sys::fake::put_romfs("Data/a.bin", &bytes);
        let s = Services::for_tests(std::sync::Arc::new(crate::disk::MemDisk::new()));
        assert_eq!(s.romfs_bytes("Data/a.bin", 10, Some(5)).unwrap(), Some(bytes[10..15].to_vec()));
        assert_eq!(s.romfs_bytes("Data/a.bin", 98, Some(5)).unwrap(), Some(bytes[98..].to_vec()));
        assert_eq!(s.romfs_bytes("Data/a.bin", 200, Some(5)).unwrap(), Some(Vec::new()));
        assert_eq!(s.romfs_bytes("Data/a.bin", 0, None).unwrap(), Some(bytes));
        assert_eq!(s.romfs_bytes("Data/none.bin", 0, None).unwrap(), None);
    }
}
