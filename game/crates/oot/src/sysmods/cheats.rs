//! Cheats of the mods' Atmosphere cheat files: their game access (host/cheats.c).
//!
//! A cheat file is `<mod>/cheats/<build id>.txt`, the build id the first 8 bytes of the game code's build id in hex
//! (`E0F3CCFAF50065AE.txt` for 1.1.1), as Atmosphere and the emulators name it. Its data cheats run in a VM after
//! Atmosphere's dmnt cheat VM (the Cheats mod's), at every frame the game presents. Memory is the guest's, at its own
//! addresses, and only what the game was given: a read outside it ends the cheat's run, a write there is left out.
//! Regions: 0 main (the game's code module), 1 the heap; 2 the alias and 3 the ASLR regions have no counterpart here
//! and read as 0 (their cheats find nothing). Writes are marked for the GPU's copies as the game's own are.
//!
//! A cheat that writes the game's code (opcode 0 below the end of main's code) cannot work here: the code is compiled
//! ahead of time, so it is not supported (an ExeFS patch, `.pchtxt`, does it instead).

use crate::layout::sysmods::cheats as layout;
use crate::mem;

/// The cheat file's name for this build: the first 16 hex digits of the main build id, upper case, and `.txt`
/// (matched in any case).
#[must_use]
pub fn file_name() -> String {
    let id = host_sys::info::build_id();
    let head: String = id.chars().take(16).collect();
    format!("{}.txt", head.to_ascii_uppercase())
}

/// A region a cheat's address counts from.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Region {
    /// The game's code module, main.
    Main,
    /// The heap.
    Heap,
    /// The alias region: none here.
    Alias,
    /// The ASLR region: none here.
    Aslr,
}

impl Region {
    /// The region of a cheat's region number (`M`); anything past 3 is none.
    #[must_use]
    pub fn of(m: u32) -> Option<Self> {
        match m {
            0 => Some(Region::Main),
            1 => Some(Region::Heap),
            2 => Some(Region::Alias),
            3 => Some(Region::Aslr),
            _ => None,
        }
    }

    /// Its base (`region`): main's and the heap's; 0 for the others, which have no counterpart here.
    #[must_use]
    pub fn base(self) -> u64 {
        match self {
            Region::Main => host_sys::info::main_image().base,
            Region::Heap => layout::HEAP_BASE,
            Region::Alias | Region::Aslr => 0,
        }
    }
}

/// The base of region number `m` (0 for a region with none).
#[must_use]
pub fn region_base(m: u32) -> u64 {
    Region::of(m).map_or(0, Region::base)
}

/// Whether `offset` from main's base is in main's code: a store there is a cheat this build cannot run.
#[must_use]
pub fn in_main_code(offset: u64) -> bool {
    let main = host_sys::info::main_image();
    offset < main.code_end.saturating_sub(main.base)
}

/// Whether `addr` is in main's code (compiled, never read from guest memory: written there, nothing changes).
#[must_use]
pub fn is_code(addr: u64) -> bool {
    let main = host_sys::info::main_image();
    (main.base..main.code_end).contains(&addr)
}

/// A cheat's memory access: `width` bytes (1, 2, 4 or 8), little-endian.
fn width_ok(width: usize) -> bool {
    matches!(width, 1 | 2 | 4 | 8)
}

/// The `width`-byte number at `addr` (`rd`): `None` when any byte is outside what the game was given (or `addr` is
/// 0).
#[must_use]
pub fn read(addr: u64, width: usize) -> Option<u64> {
    if addr == 0 || !width_ok(width) {
        return None;
    }
    let mut b = [0u8; 8];
    mem::read_bytes(addr, 0, &mut b[..width]).then(|| u64::from_le_bytes(b))
}

/// Writes the low `width` bytes of `v` at `addr` (`wr`), marking them as the game's own stores are: nothing when they
/// cannot be read, already hold it, or are main's code. Whether it was written.
pub fn write(addr: u64, width: usize, v: u64) -> bool {
    let Some(now) = read(addr, width) else { return false };
    let bytes = v.to_le_bytes();
    if now.to_le_bytes()[..width] == bytes[..width] {
        return false; // (unchanged: no write)
    }
    if is_code(addr) {
        return false; // (the code: compiled, never read from here)
    }
    mem::write_bytes(addr, 0, &bytes[..width])
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn a_write_that_changes_nothing_is_not_made() {
        fake::reset();
        let a = 0x10_0000_0000u64;
        fake::map(a, 0x10);
        assert!(write(a, 4, 0x1122_3344));
        assert_eq!(read(a, 4), Some(0x1122_3344));
        assert_eq!(read(a, 2), Some(0x3344));
        let marks = fake::marks().len();
        assert!(!write(a, 4, 0x1122_3344), "unchanged");
        assert_eq!(fake::marks().len(), marks);
        assert_eq!(read(a + 0xe, 4), None, "past what the game was given");
        assert!(!write(a + 0xe, 4, 1));
        assert_eq!(read(a, 3), None, "no such width");
    }

    #[test]
    fn regions_without_a_counterpart_are_zero() {
        assert_eq!(region_base(1), layout::HEAP_BASE);
        assert_eq!(region_base(2), 0);
        assert_eq!(region_base(9), 0);
    }
}
