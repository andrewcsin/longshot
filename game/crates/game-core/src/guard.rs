//! `actors.guarded`: the hits an actor blocked, noted on the game's threads at the game's guard function
//! (`actors.guard`), taken at the acquire phase as `rules`' damage notes are.
//!
//! The site is at the entry of the function the game hands a blocked hit to the defender's life component with
//! (`f_80addb90(record, hit)`): x0 the guard record inside the life component, x1 the hit. It only reads: the guard
//! type (the reaction the block gives the defender) before the function turns a 9 into 0, and whether the defender's
//! Nayru's Love took it. Noted only while a mod watches.
//!
//! The ring is a sequence lock as `rules`' is: each note's sequence odd while it is written, 2 * (its ticket + 1) once
//! whole; the taker reads its sequence, its fields, its sequence again. No lock and no wait on either side.

use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering, fence};

use game_sites::{MainCell, MainThread};

use crate::layout::guard as layout;

/// One block as the site saw it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Guard {
    /// The defender's life component.
    pub target: u64,
    /// The reaction the block gives the defender, by [`layout::GUARD_TYPES`].
    pub guard_type: u32,
    /// The defender's Nayru's Love took the hit.
    pub nayrus_love: bool,
}

/// A guard type's name, `None` for a value the game's list has no name for.
#[must_use]
pub fn guard_type_name(value: u32) -> Option<&'static str> {
    layout::GUARD_TYPES.get(value as usize).copied()
}

/// The block at the guard function's entry: the record's life component and the hit's guard fields, `None` when the hit
/// was not blocked (the function also takes a hit that landed) or a field cannot be read (bounded reads). Pure but for
/// the reads.
#[must_use]
pub fn read(record: u64, hit: u64) -> Option<Guard> {
    let target = record.checked_sub(layout::RECORD_IN_LIFE).filter(|&t| t != 0)?;
    if layout::HIT_GUARDED.read(hit)? == 0 {
        return None;
    }
    let guard_type = layout::HIT_GUARD_TYPE.read(hit)?;
    let flags = layout::HIT_GUARD_FLAGS.read(hit)?;
    Some(Guard { target, guard_type, nayrus_love: flags & layout::NAYRUS_LOVE != 0 })
}

const RING: u64 = 256;

struct Note {
    seq: AtomicU64,
    target: AtomicU64,
    guard_type: AtomicU32,
    nayrus_love: AtomicBool,
}

impl Note {
    const fn new() -> Self {
        Self {
            seq: AtomicU64::new(0),
            target: AtomicU64::new(0),
            guard_type: AtomicU32::new(0),
            nayrus_love: AtomicBool::new(false),
        }
    }

    fn store(&self, g: &Guard) {
        let r = Ordering::Relaxed;
        self.target.store(g.target, r);
        self.guard_type.store(g.guard_type, r);
        self.nayrus_love.store(g.nayrus_love, r);
    }

    fn load(&self) -> Guard {
        let r = Ordering::Relaxed;
        Guard {
            target: self.target.load(r),
            guard_type: self.guard_type.load(r),
            nayrus_love: self.nayrus_love.load(r),
        }
    }
}

static NOTES: [Note; RING as usize] = [const { Note::new() }; RING as usize];
/// The next ticket: any thread.
static HEAD: AtomicU64 = AtomicU64::new(0);
/// A mod watches: the site notes.
static WATCHING: AtomicBool = AtomicBool::new(false);

/// The taker's side of the ring (the main thread's).
struct Taker {
    tail: u64,
    lost: u32,
}

static TAKER: MainCell<Taker> = MainCell::new(Taker { tail: 0, lost: 0 });

/// Note one block (any thread).
pub fn note(g: Guard) {
    let t = HEAD.fetch_add(1, Ordering::Relaxed);
    let n = &NOTES[(t % RING) as usize];
    n.seq.store(2 * t + 1, Ordering::Relaxed);
    fence(Ordering::Release);
    n.store(&g);
    n.seq.store(2 * t + 2, Ordering::Release);
}

/// `actors.guard`'s callback (worker threads): note the block while a mod watches. Reads only.
pub fn site(record: u64, hit: u64) {
    if !WATCHING.load(Ordering::Relaxed) {
        return;
    }
    if let Some(g) = read(record, hit) {
        note(g);
    }
}

/// The guard watch on or off: on, the site notes each block (nothing from before it). Main thread.
pub fn watch(main: &MainThread, on: bool) {
    if on && !WATCHING.load(Ordering::Relaxed) {
        TAKER.borrow(main).tail = HEAD.load(Ordering::Acquire);
    }
    WATCHING.store(on, Ordering::Relaxed);
}

/// Whether the guard watch is on.
#[must_use]
pub fn watching() -> bool {
    WATCHING.load(Ordering::Relaxed)
}

/// The blocks noted since the last take, in order, at most `cap` (the rest at the next take). Past 256 between two
/// takes the oldest are lost ([`lost`] counts them). Main thread, the acquire phase.
#[must_use]
pub fn take(main: &MainThread, cap: usize) -> Vec<Guard> {
    let mut tk = TAKER.borrow(main);
    let mut out = Vec::new();
    let head = HEAD.load(Ordering::Acquire);
    if head - tk.tail > RING {
        tk.lost = tk.lost.wrapping_add((head - tk.tail - RING) as u32);
        tk.tail = head - RING;
    }
    while tk.tail < head && out.len() < cap {
        let t = tk.tail;
        let n = &NOTES[(t % RING) as usize];
        let s1 = n.seq.load(Ordering::Acquire);
        if s1 < 2 * t + 2 {
            break;
        }
        let g = n.load();
        fence(Ordering::Acquire);
        let s2 = n.seq.load(Ordering::Relaxed);
        tk.tail += 1;
        if s1 != 2 * t + 2 || s2 != s1 {
            tk.lost = tk.lost.wrapping_add(1);
            continue;
        }
        out.push(g);
    }
    out
}

/// Blocks lost since the start.
#[must_use]
pub fn lost(main: &MainThread) -> u32 {
    TAKER.borrow(main).lost
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn a_block_is_read_from_the_hit_before_the_game_turns_a_9_into_0() {
        fake::reset();
        let life = 0x1000_2000;
        let hit = 0x1000_4000;
        fake::map(hit, 0x100);
        fake::write_u32(hit + layout::HIT_GUARD_TYPE.offset(), 3);
        fake::write_u32(hit + layout::HIT_GUARDED.offset(), 2);
        fake::write(hit + layout::HIT_GUARD_FLAGS.offset(), &[0]);
        let shield = read(life + layout::RECORD_IN_LIFE, hit);
        assert_eq!(shield, Some(Guard { target: life, guard_type: 3, nayrus_love: false }), "a shield's block");
        fake::write(hit + layout::HIT_GUARD_FLAGS.offset(), &[layout::NAYRUS_LOVE]);
        assert_eq!(read(life + layout::RECORD_IN_LIFE, hit).map(|g| g.nayrus_love), Some(true), "Nayru's Love's");
        fake::write_u32(hit + layout::HIT_GUARD_TYPE.offset(), 9);
        assert_eq!(read(life + layout::RECORD_IN_LIFE, hit).map(|g| g.guard_type), Some(9), "the game's own 9, kept");
        assert_eq!(read(0x10, hit), None, "no life component under the record");
        fake::write_u32(hit + layout::HIT_GUARDED.offset(), 0);
        fake::write_u32(hit + layout::HIT_GUARD_TYPE.offset(), 0);
        assert_eq!(read(life + layout::RECORD_IN_LIFE, hit), None, "a hit that landed: the game takes it here too");
        assert_eq!(guard_type_name(3), Some("Guard"));
        assert_eq!(guard_type_name(5), Some("MediumHit"));
        assert_eq!(guard_type_name(28), None, "a value with no name");
    }
}
