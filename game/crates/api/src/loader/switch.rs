//! The mods' ExeFS patches, switched at a start without a build (`host/mod_switch.c`).
//!
//! A mod's ExeFS patches are written into the game's code before it is translated, so the code a mod changes is
//! fixed when the game is built. For the mods that were in the mods folder then, the build translates that code both
//! ways: each such mod is a switch, a byte of `hos_patch_on[]`, and every function its patches change looks at its
//! switches when it is entered and runs the version for their state. The switches are set once, before any of the
//! game's code runs: the image holds the game as with every switch on; the build's table has, for every byte a switch
//! writes, first what is there with every switch off, then each byte written there in the mods' order, with its
//! switch (or "always": a mod built in for good).
//!
//! What lives here is the decision, as data: [`Tables`] are the build's (read by `longshot-game` from the lifted
//! code's exports), [`apply`] says which bytes to set; `longshot-game` writes them into guest memory. Which switch is
//! on is the loader's (a mod that is on and was built in as the build's list says).

/// A byte of the table that is the game's own (every switch off).
pub const SET_GAME: u8 = 0xFF;
/// A byte of a mod built in for good.
pub const SET_ALWAYS: u8 = 0xFE;
/// The most switches.
pub const SWITCH_MAX: usize = 254;

/// The build's switch tables, as the translated game exports them.
#[derive(Debug, Clone, Copy)]
pub struct Tables<'a> {
    /// How many switches there are (`hos_patch_count`).
    pub count: usize,
    /// Each byte's place, an offset from main's guest address (`hos_patch_write_off`).
    pub offsets: &'a [u32],
    /// Each byte (`hos_patch_write_byte`).
    pub bytes: &'a [u8],
    /// Each byte's switch, or [`SET_GAME`] or [`SET_ALWAYS`] (`hos_patch_write_set`).
    pub sets: &'a [u8],
}

/// What [`apply`] decided.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Applied {
    /// Each switch's byte for `hos_patch_on[]`, in order.
    pub on: Vec<bool>,
    /// The bytes to write, in the table's order (a later one at the same place wins), as (offset, byte).
    pub writes: Vec<(u32, u8)>,
}

impl Applied {
    /// How many switches are on.
    #[must_use]
    pub fn count_on(&self) -> usize {
        self.on.iter().filter(|&&o| o).count()
    }
}

/// The switches set as `on` says (switch number to on), and the bytes that match them: the game's own, a mod's built
/// in for good, and each switched-on mod's, in the table's order.
#[must_use]
pub fn apply(t: &Tables<'_>, on: impl Fn(usize) -> bool) -> Applied {
    let count = t.count.min(SWITCH_MAX);
    let on: Vec<bool> = (0..count).map(on).collect();
    let n = t.offsets.len().min(t.bytes.len()).min(t.sets.len());
    let writes = (0..n)
        .filter(|&i| {
            let s = t.sets[i];
            s == SET_GAME || s == SET_ALWAYS || on.get(usize::from(s)).copied().unwrap_or(false)
        })
        .map(|i| (t.offsets[i], t.bytes[i]))
        .collect();
    Applied { on, writes }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_game_then_each_switch_on_in_order() {
        let t = Tables {
            count: 2,
            offsets: &[0x10, 0x10, 0x10, 0x20, 0x30],
            bytes: &[0xAA, 0x01, 0x02, 0x03, 0x04],
            sets: &[SET_GAME, 0, 1, SET_ALWAYS, 0],
        };
        let a = apply(&t, |s| s == 1);
        assert_eq!(a.on, [false, true]);
        assert_eq!(a.writes, [(0x10, 0xAA), (0x10, 0x02), (0x20, 0x03)]);
        assert_eq!(a.count_on(), 1);
    }
}
