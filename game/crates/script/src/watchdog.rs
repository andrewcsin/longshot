//! The watchdog: one thread for every runtime (a mod's, a worker's, a content module's), started with the first.
//!
//! QuickJS-ng polls its interrupt every 10,000 steps, and a step is a call or a jump back however long a builtin it
//! calls runs; so each [`WATCH_TICK_MS`](crate::limits::WATCH_TICK_MS) this thread looks at every registered runtime's
//! `watch_at` (the wall clock's time from which its running call may be past its CPU budget) and `cancel`, and has the
//! interpreter of one that is due poll at its next step (`longshot_qjs_poll_soon`). The interrupt handler decides, by
//! the call's own deadline: an ask too many costs one look at the clock.
//!
//! **The one shared structure.** The registry ([`Registry`]) is the crate's only state shared by every runtime: a list
//! of [`Watch`]es under a read-write lock, taken shared by the thread and exclusively to add or remove one, so a
//! runtime is off it before its context is freed. A [`Watch`] also guards its target with its own lock, so a stop from
//! another thread ([`InterruptHandle::interrupt`]) never pokes a freed context.

use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};
use std::sync::{Arc, Condvar, Mutex, OnceLock, PoisonError, RwLock};
use std::time::Duration;

use crate::qjs::PollTarget;

/// One runtime as the watchdog sees it.
#[derive(Debug)]
pub struct Watch {
    /// The wall clock's time from which the running call may be past its budget; 0 when nothing runs.
    watch_at: AtomicI64,
    /// Set from another thread: the running code is interrupted (a worker being stopped).
    cancel: AtomicBool,
    target: Mutex<Option<PollTarget>>,
}

impl Watch {
    /// The time the running call is looked at from (0: none runs).
    pub(crate) fn set_watch_at(&self, at: i64) {
        self.watch_at.store(at, Ordering::Relaxed);
    }

    /// `ns` added to the time it is looked at from (a compile that no budget counts).
    pub(crate) fn add_watch_at(&self, ns: i64) {
        self.watch_at.fetch_add(ns, Ordering::Relaxed);
    }

    /// Whether its code was cancelled.
    pub(crate) fn cancelled(&self) -> bool {
        self.cancel.load(Ordering::Relaxed)
    }

    fn poke(&self) {
        if let Some(t) = *self.target.lock().unwrap_or_else(PoisonError::into_inner) {
            t.poll_soon();
        }
    }
}

/// What the watchdog and other threads hold of a runtime: `Send`, so a worker's mod can stop it from the main thread.
#[derive(Debug, Clone)]
pub struct InterruptHandle {
    watch: Arc<Watch>,
}

impl InterruptHandle {
    /// The running code stopped at its next poll, and any code it runs later: an uncatchable interrupt.
    pub fn interrupt(&self) {
        self.watch.cancel.store(true, Ordering::Relaxed);
        self.watch.poke();
    }

    /// Whether it was interrupted.
    #[must_use]
    pub fn interrupted(&self) -> bool {
        self.watch.cancelled()
    }
}

/// The registry of watched runtimes, and the thread that looks at them.
struct Registry {
    list: RwLock<Vec<Arc<Watch>>>,
    started: Mutex<bool>,
    some: Condvar,
}

fn registry() -> &'static Registry {
    static R: OnceLock<Registry> = OnceLock::new();
    R.get_or_init(|| Registry { list: RwLock::new(Vec::new()), started: Mutex::new(false), some: Condvar::new() })
}

fn run() {
    let r = registry();
    loop {
        {
            // (with no runtime, it sleeps until one is made)
            let mut started = r.started.lock().unwrap_or_else(PoisonError::into_inner);
            while r.list.read().unwrap_or_else(PoisonError::into_inner).is_empty() {
                started = r.some.wait(started).unwrap_or_else(PoisonError::into_inner);
            }
        }
        {
            let list = r.list.read().unwrap_or_else(PoisonError::into_inner);
            let now = host_sys::time::now_ns();
            for w in list.iter() {
                let at = w.watch_at.load(Ordering::Relaxed);
                if (at != 0 && now >= at) || w.cancelled() {
                    w.poke();
                }
            }
        }
        std::thread::sleep(Duration::from_millis(crate::limits::WATCH_TICK_MS));
    }
}

/// A runtime watched from now: its target poked when its call is due. The thread starts with the first. `None` when
/// the thread could not start (the runtime's budgets still hold at each poll; only a long builtin goes unseen).
pub(crate) fn register(target: PollTarget) -> Arc<Watch> {
    let w = Arc::new(Watch {
        watch_at: AtomicI64::new(0),
        cancel: AtomicBool::new(false),
        target: Mutex::new(Some(target)),
    });
    let r = registry();
    r.list.write().unwrap_or_else(PoisonError::into_inner).push(Arc::clone(&w));
    let mut started = r.started.lock().unwrap_or_else(PoisonError::into_inner);
    if !*started {
        // (it must run while the main thread is busy; a small stack: it only reads atomics)
        *started = std::thread::Builder::new().name("script watchdog".into()).stack_size(64 << 10).spawn(run).is_ok();
    }
    r.some.notify_all();
    w
}

/// A runtime no longer watched, before its context is freed: after this, neither the thread nor a handle pokes it.
pub(crate) fn unregister(w: &Arc<Watch>) {
    registry().list.write().unwrap_or_else(PoisonError::into_inner).retain(|x| !Arc::ptr_eq(x, w));
    *w.target.lock().unwrap_or_else(PoisonError::into_inner) = None;
}

/// The handle of a watched runtime.
pub(crate) fn handle(w: &Arc<Watch>) -> InterruptHandle {
    InterruptHandle { watch: Arc::clone(w) }
}
