//! Engine command-list handles stored behind the game's command buffers (`0xC0` bytes at `[dl+0x38]+0x188`) and
//! deferred display-list entries (`dl_entry+0x50`).
//!
//! Each live engine command buffer carries a 16-byte header `{magic, slot, gen, flags}` at offset `0` of its CB blob
//! (leaving `cb+0x10` `CMD_GUEST_FLAG` and the rest of the blob as main's code leaves it); deferred queue entries
//! carry a tagged handle `DEFERRED_HANDLE_TAG | (gen << 16) | slot` in `dl_entry+0x50`. Stale slots and wrapped
//! generations are rejected by checking `gen` against the thread-safe slot table.

use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Mutex, MutexGuard, PoisonError};
use std::thread::ThreadId;

use guest::GuestCtx;

use crate::engine::{Backend, ListId};
use crate::mem;

/// Magic tag written at offset 0 of an engine-backed command buffer (`"ELST"`).
pub const LIST_MAGIC: u32 = 0x5453_4c45;

/// Tag prefix written into `dl_entry + 0x50` for deferred engine command lists submitted by `0x80527f00`.
pub const DEFERRED_HANDLE_TAG: u64 = 0xEE51_0000_0000_0000;

/// Mask isolating [`DEFERRED_HANDLE_TAG`] in a 64-bit recording handle.
pub const DEFERRED_HANDLE_MASK: u64 = 0xFFFF_0000_0000_0000;

/// Byte offset of the 16-byte engine header inside a `0xC0`-byte `NVNcommandBuffer` (`> sizeof(nvn_cmd)` at `0x90`).
pub const HEADER_OFFSET: u64 = 0xA0;
const HEADER_BYTES: u64 = 16;
const MAGIC_OFF: u64 = HEADER_OFFSET;
const SLOT_OFF: u64 = HEADER_OFFSET + 0x04;
const GEN_OFF: u64 = HEADER_OFFSET + 0x08;
const FLAGS_OFF: u64 = HEADER_OFFSET + 0x0c;

const MAX_SLOTS: usize = 0x1_0000;

#[derive(Clone, Copy)]
enum Entry {
    Recording { list: ListId, cb: u64, owner: ThreadId, epoch: u64 },
    Deferred { list: ListId },
}

struct Slot {
    generation: u32,
    entry: Option<Entry>,
}

struct Table {
    slots: Vec<Slot>,
    free: Vec<u32>,
}

impl Table {
    const fn new() -> Self {
        Self { slots: Vec::new(), free: Vec::new() }
    }

    fn alloc(&mut self, entry: Entry) -> Option<(u32, u32)> {
        if let Some(idx) = self.free.pop() {
            let s = &mut self.slots[idx as usize];
            if s.generation == 0 {
                s.generation = 1;
            }
            s.entry = Some(entry);
            return Some((idx, s.generation));
        }
        if self.slots.len() >= MAX_SLOTS {
            return None;
        }
        let idx = self.slots.len() as u32;
        self.slots.push(Slot { generation: 1, entry: Some(entry) });
        Some((idx, 1))
    }

    fn retire(&mut self, idx: u32) {
        let s = &mut self.slots[idx as usize];
        s.entry = None;
        s.generation = next_gen(s.generation);
        self.free.push(idx);
    }
}

const fn next_gen(generation: u32) -> u32 {
    let n = generation.wrapping_add(1);
    if n == 0 { 1 } else { n }
}

static TABLE: Mutex<Table> = Mutex::new(Table::new());
static DISCARD_LOGGED: AtomicBool = AtomicBool::new(false);
static CURRENT_EPOCH: AtomicU64 = AtomicU64::new(0);

/// Advances the global present epoch used to detect abandoned unsubmitted recordings on their owner thread.
pub fn bump_epoch() {
    CURRENT_EPOCH.fetch_add(1, Ordering::Relaxed);
}

fn lock_table() -> MutexGuard<'static, Table> {
    TABLE.lock().unwrap_or_else(PoisonError::into_inner)
}

fn read_header(cb: u64) -> Option<(u32, u32, u32)> {
    let magic = mem::read::<u32>(cb, MAGIC_OFF)?;
    if magic != LIST_MAGIC {
        return None;
    }
    let slot = mem::read::<u32>(cb, SLOT_OFF)?;
    let generation = mem::read::<u32>(cb, GEN_OFF)?;
    if generation == 0 {
        return None;
    }
    Some((slot, generation, mem::read::<u32>(cb, FLAGS_OFF)?))
}

fn write_header(cb: u64, magic: u32, slot: u32, generation: u32, flags: u32) -> bool {
    mem::write(cb, MAGIC_OFF, magic)
        && mem::write(cb, SLOT_OFF, slot)
        && mem::write(cb, GEN_OFF, generation)
        && mem::write(cb, FLAGS_OFF, flags)
}

fn clear_header(cb: u64) {
    let _ = write_header(cb, 0, 0, 0, 0);
}

/// Returns the live [`ListId`] backing guest command buffer `cb`, or `None` for any non-engine or stale CB.
#[must_use]
pub fn list_of(_g: &GuestCtx<'_>, cb: u64) -> Option<ListId> {
    let (slot, generation, _flags) = read_header(cb)?;
    let table = lock_table();
    let s = table.slots.get(slot as usize)?;
    if s.generation != generation {
        return None;
    }
    match s.entry {
        Some(Entry::Recording { list, .. }) => Some(list),
        _ => None,
    }
}

/// Marks guest command buffer `cb` with a fresh slot pointing to `l`.
pub fn mark_list(_g: &mut GuestCtx<'_>, cb: u64, l: ListId) {
    if mem::at(cb, HEADER_OFFSET, HEADER_BYTES).is_none() {
        return;
    }
    let owner = std::thread::current().id();
    let epoch = CURRENT_EPOCH.load(Ordering::Relaxed);
    let Some((slot, generation)) = lock_table().alloc(Entry::Recording { list: l, cb, owner, epoch }) else {
        return;
    };
    if !write_header(cb, LIST_MAGIC, slot, generation, 0) {
        lock_table().retire(slot);
    }
}

/// Clears the 16-byte header on `cb` and retires its live recording slot if valid.
pub fn clear_list(_g: &mut GuestCtx<'_>, cb: u64) {
    let header = read_header(cb);
    if header.is_some() || mem::read::<u32>(cb, MAGIC_OFF) == Some(LIST_MAGIC) {
        clear_header(cb);
    }
    if let Some((slot, generation, _)) = header {
        let mut table = lock_table();
        if let Some(s) = table.slots.get(slot as usize)
            && s.generation == generation
            && matches!(s.entry, Some(Entry::Recording { .. }))
        {
            table.retire(slot);
        }
    }
}

/// Allocates a tagged deferred handle for ended engine list `l`, to be stored in `dl_entry + 0x50`.
#[must_use]
pub fn defer_list(l: ListId) -> u64 {
    let Some((slot, generation)) = lock_table().alloc(Entry::Deferred { list: l }) else {
        return 0;
    };
    DEFERRED_HANDLE_TAG | (u64::from(generation) << 16) | u64::from(slot & 0xFFFF)
}

/// Returns `true` if `h` carries [`DEFERRED_HANDLE_TAG`].
#[must_use]
pub const fn is_deferred_handle(h: u64) -> bool {
    (h & DEFERRED_HANDLE_MASK) == DEFERRED_HANDLE_TAG
}

/// Consumes a tagged deferred handle `h` and returns its [`ListId`], or `None` if invalid/stale.
#[must_use]
pub fn take_deferred_list(h: u64) -> Option<ListId> {
    if !is_deferred_handle(h) {
        return None;
    }
    let slot = (h & 0xFFFF) as u32;
    let generation = ((h >> 16) & 0xFFFF_FFFF) as u32;
    if generation == 0 {
        return None;
    }
    let mut table = lock_table();
    let s = table.slots.get(slot as usize)?;
    if s.generation != generation {
        return None;
    }
    let Some(Entry::Deferred { list }) = s.entry else {
        return None;
    };
    table.retire(slot);
    Some(list)
}

fn discard_matching(b: &dyn Backend, pred: impl Fn(ThreadId, u64) -> bool) -> usize {
    let cur_thread = std::thread::current().id();
    let mut stale = Vec::new();
    {
        let mut table = lock_table();
        for idx in 0..table.slots.len() {
            let s = &table.slots[idx];
            if let Some(Entry::Recording { list, cb, owner, epoch }) = s.entry
                && owner == cur_thread
                && pred(owner, epoch)
            {
                stale.push((idx as u32, s.generation, list, cb));
                table.retire(idx as u32);
            }
        }
    }
    let n = stale.len();
    for (slot, generation, list, cb) in stale {
        if let Some((cur_slot, cur_gen, _)) = read_header(cb)
            && cur_slot == slot
            && cur_gen == generation
        {
            clear_header(cb);
        }
        b.list_discard(list);
    }
    n
}

/// Discards all lists begun and still unsubmitted on the calling thread, clearing their CB headers.
pub fn discard_unsubmitted(b: &dyn Backend) -> usize {
    discard_matching(b, |_, _| true)
}

/// Discards abandoned unsubmitted lists owned by the calling thread whose recording epoch is at least 2 behind
/// [`bump_epoch`], keeping active same-frame or cross-thread lists untouched.
pub fn discard_abandoned_on_thread(b: &dyn Backend) -> usize {
    let now = CURRENT_EPOCH.load(Ordering::Relaxed);
    discard_matching(b, |_, epoch| epoch.saturating_add(2) <= now)
}

/// Claims the one-shot log token for `frame_end_discard` (returns `true` only the first time).
pub(crate) fn claim_discard_log_once() -> bool {
    !DISCARD_LOGGED.swap(true, Ordering::Relaxed)
}

/// Resets the slot table and one-shot warning state between unit tests.
#[cfg(test)]
pub fn reset_for_test() {
    let mut table = lock_table();
    table.slots.clear();
    table.free.clear();
    DISCARD_LOGGED.store(false, Ordering::Relaxed);
    CURRENT_EPOCH.store(0, Ordering::Relaxed);
}

#[cfg(test)]
static TEST_LOCK: Mutex<()> = Mutex::new(());

#[cfg(test)]
pub(crate) fn test_lock() -> MutexGuard<'static, ()> {
    TEST_LOCK.lock().unwrap_or_else(PoisonError::into_inner)
}

#[cfg(test)]
mod tests {
    use host_sys::fake;
    use host_sys::gfx_engine::MkwVkEngListDesc;

    use super::*;
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8800_0000;

    #[test]
    fn mark_lookup_clear_and_stale_gen_rejected() {
        let _guard = test_lock();
        fake::reset();
        reset_for_test();
        fake::map(DATA, 0x1000);
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);

        mark_list(&mut g, DATA, ListId(11));
        assert_eq!(list_of(&g, DATA), Some(ListId(11)));
        let saved_hdr: [u32; 4] = [
            mem::read(DATA, MAGIC_OFF).unwrap(),
            mem::read(DATA, SLOT_OFF).unwrap(),
            mem::read(DATA, GEN_OFF).unwrap(),
            mem::read(DATA, FLAGS_OFF).unwrap(),
        ];

        clear_list(&mut g, DATA);
        assert_eq!(list_of(&g, DATA), None);
        assert_eq!(mem::read::<u32>(DATA, MAGIC_OFF), Some(0));

        // Reallocate the same slot at a new generation and restore old header bytes -> must be rejected!
        mark_list(&mut g, DATA + 0x100, ListId(22));
        assert_eq!(list_of(&g, DATA + 0x100), Some(ListId(22)));
        for (i, w) in saved_hdr.iter().enumerate() {
            assert!(mem::write(DATA, MAGIC_OFF + (i as u64) * 4, *w));
        }
        assert_eq!(list_of(&g, DATA), None, "stale generation must be rejected");
    }

    #[test]
    fn generation_wrap_skips_zero_and_deferred_takes_once() {
        let _guard = test_lock();
        fake::reset();
        reset_for_test();
        fake::map(DATA, 0x1000);
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);

        // Force slot 0 to u32::MAX so the next retire wraps to 1 (never 0).
        mark_list(&mut g, DATA, ListId(1));
        {
            let mut table = lock_table();
            table.slots[0].generation = u32::MAX;
        }
        assert!(mem::write(DATA, GEN_OFF, u32::MAX));
        clear_list(&mut g, DATA);

        let h = defer_list(ListId(99));
        assert!(is_deferred_handle(h));
        assert_eq!(((h >> 16) & 0xFFFF_FFFF) as u32, 1, "wrapped generation must skip 0");
        assert_eq!(take_deferred_list(h), Some(ListId(99)));
        assert_eq!(take_deferred_list(h), None, "deferred handle cannot be taken twice");
        assert_eq!(take_deferred_list(DEFERRED_HANDLE_TAG), None, "gen 0 rejected");
    }

    #[test]
    fn discard_unsubmitted_clears_headers_only_for_matching_slots() {
        let _guard = test_lock();
        fake::reset();
        reset_for_test();
        fake::map(DATA, 0x1000);
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        let t = Trace::new();
        let l1 = t.list_begin(&MkwVkEngListDesc::default());
        let l2 = t.list_begin(&MkwVkEngListDesc::default());

        mark_list(&mut g, DATA, l1);
        mark_list(&mut g, DATA + 0x100, l2);
        // Simulate guest overwriting the second CB header with NVN magic.
        assert!(mem::write(DATA + 0x100, MAGIC_OFF, 0x4244_4d43u32));

        assert_eq!(discard_unsubmitted(&t), 2);
        assert_eq!(mem::read::<u32>(DATA, MAGIC_OFF), Some(0));
        assert_eq!(mem::read::<u32>(DATA + 0x100, MAGIC_OFF), Some(0x4244_4d43));
        assert!(t.calls().contains(&Call::ListDiscard(l1)));
        assert!(t.calls().contains(&Call::ListDiscard(l2)));
    }

    #[test]
    fn cross_thread_and_epoch_discard_stays_on_owner_thread() {
        let _guard = test_lock();
        fake::reset();
        reset_for_test();
        fake::map(DATA, 0x1000);
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        let t = Trace::new();
        let l_worker = t.list_begin(&MkwVkEngListDesc::default());
        let l_main = t.list_begin(&MkwVkEngListDesc::default());

        let cb_worker = DATA;
        let cb_main = DATA + 0x100;
        std::thread::scope(|s| {
            s.spawn(|| {
                let mut r2 = guest::Ctx::zeroed();
                let mut g2 = GuestCtx::new(&mut r2);
                mark_list(&mut g2, cb_worker, l_worker);
                assert_eq!(discard_abandoned_on_thread(&t), 0, "fresh recording must not be discarded");
            });
        });

        mark_list(&mut g, cb_main, l_main);
        assert_eq!(discard_unsubmitted(&t), 1, "must only discard calling thread's list");
        assert!(t.calls().contains(&Call::ListDiscard(l_main)));
        assert!(!t.calls().contains(&Call::ListDiscard(l_worker)));

        // Re-mark on main thread at epoch 0, bump 2 epochs -> abandoned discard picks it up on owner thread.
        let l_old = t.list_begin(&MkwVkEngListDesc::default());
        mark_list(&mut g, DATA + 0x200, l_old);
        bump_epoch();
        assert_eq!(discard_abandoned_on_thread(&t), 0, "1 epoch old stays live across swap");
        bump_epoch();
        assert_eq!(discard_abandoned_on_thread(&t), 1, "2 epochs old discarded on owner thread");
        assert!(t.calls().contains(&Call::ListDiscard(l_old)));
    }
}
