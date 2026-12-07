//! The sound stop queue's adder runs under the queue's own lock (sound.stopQueueAdd, a wrap of f_833316a0).
//!
//! A module of the sound manager keeps a queue of sounds to stop: the count of nodes queued (+0x128), the queue's
//! room (+0x12c), the array of queued nodes (+0x130) and a list of free nodes (+0x138), under the module's nn::os
//! mutex (+0x30). Its update (f_83330fc0 on the music manager's +0x2f8, through the manager's vt+0x38 f_83376460,
//! which the sound job's phase 0 calls in its third module loop, on a worker thread or the main thread) locks the mutex, stops each queued sound, puts the nodes back on the free
//! list and empties the queue; the module's other users (f_833315a0, f_83331770, f_83331f10) lock it too. The adder,
//! f_833316a0 (a sound to stop, from an actor's teardown through f_83376f60 and the music manager's +0x2f8), takes a
//! node off the free list, writes it and appends it with no lock at all. Run on another thread while the update walks
//! the queue or rebuilds the free list, the update read a node the adder had not written yet (null: the read of guest
//! 0 with the update's return 0x83331040 on top of the stack, issues #2442 and #3455, entering adult Lost Woods), or
//! the free list lost a node and the adder took a null one (the write at guest 0 after 0x833316e8). Seen since v3.0.0
//! (6 virtual cores then), on every vendor's cards and at a frame rate cap of 60.
//!
//! The wrap runs the whole adder with the module's mutex held, as the update and the other users run, its immediate
//! stop through f_83331480 included (the update calls that under the lock too). The mutex is recursive for its
//! thread (the game's and the host's), so an adder reached from inside the update cannot block itself.
//!
//! An adder that finds the mutex held by another thread (the update, or another user of the queue, running at that
//! moment) is the overlap the game's adder ran into unguarded: those are counted, and the log says so at the 1st,
//! 10th, 100th ... of them (`sound queue: ...`).
//!
//! `HOS_SOUND_QUEUE_LOCK=0` turns it off (a kill switch, read once): the adder runs with no lock, as the game shipped.

use core::sync::atomic::{AtomicI32, AtomicU64, Ordering};

use host_sys::Ctx;

use crate::layout::fixes::sound_queue as layout;

static ADDS: AtomicU64 = AtomicU64::new(0);
static WAITS: AtomicU64 = AtomicU64::new(0);
/// `HOS_SOUND_QUEUE_LOCK` as read: -1 not yet, 0 off, 1 on.
static MODE: AtomicI32 = AtomicI32::new(-1);

/// Whether the adder takes the queue's lock: on unless `HOS_SOUND_QUEUE_LOCK=0` (read once).
#[must_use]
pub fn on() -> bool {
    let mut m = MODE.load(Ordering::Acquire);
    if m < 0 {
        let off =
            host_sys::paths::switch("HOS_SOUND_QUEUE_LOCK").is_some_and(|v| crate::fixes::high_fps::value_off(&v));
        let want = i32::from(!off);
        if MODE.compare_exchange(-1, want, Ordering::Release, Ordering::Acquire).is_ok() && want == 0 {
            host_sys::log::info(
                "sound queue: HOS_SOUND_QUEUE_LOCK=0: the stop queue's adder runs with no lock, as shipped",
            );
        }
        m = MODE.load(Ordering::Acquire);
    }
    m == 1
}

/// Runs `body` (the adder, on its own context `c`) with the stop queue's mutex of `module` held, locked and unlocked
/// as the game's own LockMutex and UnlockMutex do it. A null module, or the switch off ([`on`]), runs `body` alone,
/// as the game would.
pub fn add_locked(module: u64, c: *mut Ctx, body: impl FnOnce()) {
    add_with(module, c, on(), body);
}

/// [`add_locked`] with the switch given: `lock` false runs `body` alone.
fn add_with(module: u64, c: *mut Ctx, lock: bool, body: impl FnOnce()) {
    if module == 0 || !lock {
        body();
        return;
    }
    let mutex = module + layout::MUTEX;
    let waited = host_sys::sync::guest_mutex_lock(mutex, c);
    let adds = ADDS.fetch_add(1, Ordering::Relaxed) + 1;
    if waited {
        let waits = WAITS.fetch_add(1, Ordering::Relaxed) + 1;
        if is_power_of_ten(waits) {
            host_sys::log::info(&format!(
                "sound queue: the stop queue's adder found its lock held by another thread {waits} times in {adds} adds \
                 (the queue's update or another user running then): it waited, where the game's own adder ran on (#3455)"
            ));
        }
    }
    body();
    host_sys::sync::guest_mutex_unlock(mutex);
}

/// Whether `n` is 1, 10, 100 ...
fn is_power_of_ten(mut n: u64) -> bool {
    while n >= 10 && n.is_multiple_of(10) {
        n /= 10;
    }
    n == 1
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const MODULE: u64 = 0x10_8a90_9da8;

    #[test]
    fn the_adder_runs_with_the_queues_mutex_held() {
        fake::reset();
        let mut held = Vec::new();
        add_locked(MODULE, core::ptr::null_mut(), || held = fake::guest_mutexes_held());
        assert_eq!(held, vec![MODULE + 0x30], "the adder ran under the module's +0x30 mutex, as the update does");
        assert!(fake::guest_mutexes_held().is_empty(), "the mutex is given back after it");
    }

    #[test]
    fn an_adder_that_waited_for_the_lock_is_counted() {
        fake::reset();
        fake::guest_mutex_busy(MODULE + 0x30);
        let before = WAITS.load(Ordering::Relaxed);
        add_locked(MODULE, core::ptr::null_mut(), || {});
        assert_eq!(WAITS.load(Ordering::Relaxed), before + 1, "a wait for the lock is counted");
        assert!(fake::guest_mutexes_held().is_empty());
    }

    #[test]
    fn the_log_line_comes_at_powers_of_ten() {
        let at: Vec<u64> = (1..=1000).filter(|&n| is_power_of_ten(n)).collect();
        assert_eq!(at, vec![1, 10, 100, 1000]);
    }

    #[test]
    fn the_switch_off_runs_the_adder_with_no_lock_as_shipped() {
        fake::reset();
        let mut held = vec![0];
        add_with(MODULE, core::ptr::null_mut(), false, || held = fake::guest_mutexes_held());
        assert!(held.is_empty(), "HOS_SOUND_QUEUE_LOCK=0: no lock around the adder");
        let mut held = Vec::new();
        add_with(MODULE, core::ptr::null_mut(), true, || held = fake::guest_mutexes_held());
        assert_eq!(held, vec![MODULE + 0x30], "on: the module's mutex");
    }

    #[test]
    fn a_null_module_runs_the_adder_alone() {
        fake::reset();
        let mut ran = false;
        add_locked(0, core::ptr::null_mut(), || {
            ran = true;
            assert!(fake::guest_mutexes_held().is_empty());
        });
        assert!(ran);
    }
}
