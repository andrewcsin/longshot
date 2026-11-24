//! A call into the API: who makes it, from where, and what the engine lends the service for it.

use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};

use game_sites::MainThread;

use crate::error::{ApiError, ApiResult};
use crate::value::{CallbackId, Value};

/// Where a mod's code runs (the schema's `[[context]]`s).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Context {
    /// The mod's own interpreter (or a native mod), run only in the serial phases of the frame.
    Mod,
    /// A worker the mod started: a host thread with no game API.
    Worker,
    /// The mod's content module, run once while the game starts.
    Content,
}

impl Context {
    /// Its name in the schema.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Context::Mod => "mod",
            Context::Worker => "worker",
            Context::Content => "content",
        }
    }

    /// Its bit in a function's `contexts` set.
    #[must_use]
    pub fn bit(self) -> u8 {
        match self {
            Context::Mod => 1,
            Context::Worker => 2,
            Context::Content => 4,
        }
    }
}

/// A mod's id: `"owner/name"`, or `"system/<name>"` for a system mod.
#[derive(Debug, Clone, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct ModId(Arc<str>);

impl ModId {
    /// The id, as the manifest gives it (checked by the loader).
    pub fn new(id: impl Into<Arc<str>>) -> Self {
        Self(id.into())
    }

    /// The text.
    #[must_use]
    pub fn as_str(&self) -> &str {
        &self.0
    }

    /// Whether it is a system mod's.
    #[must_use]
    pub fn is_system(&self) -> bool {
        self.0.starts_with("system/")
    }
}

impl std::fmt::Display for ModId {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

/// An asynchronous call's answer, settled later from any thread; the engine hands it to the script at the next
/// acquire phase (`modrt_promises_settle`).
pub struct Promise {
    id: u64,
    to: Arc<Settlements>,
}

impl Promise {
    /// Settles it with a value.
    pub fn resolve(self, v: Value) {
        self.to.push(self.id, Ok(v));
    }

    /// Settles it with an error.
    pub fn reject(self, e: ApiError) {
        self.to.push(self.id, Err(e));
    }

    /// Its number, for the engine.
    #[must_use]
    pub fn id(&self) -> u64 {
        self.id
    }
}

impl std::fmt::Debug for Promise {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "Promise({})", self.id)
    }
}

/// The answers settled and not yet handed to the mods: any thread settles, the main thread takes them.
#[derive(Default)]
pub struct Settlements {
    queue: Mutex<Vec<(u64, ApiResult<Value>)>>,
}

impl Settlements {
    fn push(&self, id: u64, r: ApiResult<Value>) {
        self.queue.lock().unwrap_or_else(std::sync::PoisonError::into_inner).push((id, r));
    }

    /// Every answer settled since the last take, in the order they came (main thread).
    pub fn take(&self, _main: &MainThread) -> Vec<(u64, ApiResult<Value>)> {
        std::mem::take(&mut *self.queue.lock().unwrap_or_else(std::sync::PoisonError::into_inner))
    }

    /// A new promise numbered `id` that settles into this queue.
    #[must_use]
    pub fn promise(self: &Arc<Self>, id: u64) -> Promise {
        Promise { id, to: Arc::clone(self) }
    }
}

/// The bytes a mod's runtimes use, and the most they may: every allocation of its interpreter, and of its workers'
/// interpreters, is charged to one counter against one limit; what the host keeps for a mod outside them (a worker's
/// queued messages, a call to another mod waiting) is charged to the same counter. Atomic: any thread charges it.
#[derive(Debug)]
pub struct HeapCounter {
    used: AtomicUsize,
    limit: usize,
}

impl HeapCounter {
    /// A counter at zero with `limit` bytes to give.
    #[must_use]
    pub fn new(limit: usize) -> Arc<Self> {
        Arc::new(Self { used: AtomicUsize::new(0), limit })
    }

    /// `n` more bytes charged: `true`, or `false` (nothing charged) when they would pass the limit.
    pub fn charge(&self, n: usize) -> bool {
        if n > usize::MAX / 2 {
            return false;
        }
        let now = self.used.fetch_add(n, Ordering::Relaxed).wrapping_add(n);
        if now >= n && now <= self.limit {
            return true;
        }
        self.used.fetch_sub(n, Ordering::Relaxed);
        false
    }

    /// `n` bytes given back.
    pub fn uncharge(&self, n: usize) {
        self.used.fetch_sub(n, Ordering::Relaxed);
    }

    /// The bytes in use now.
    #[must_use]
    pub fn used(&self) -> usize {
        self.used.load(Ordering::Relaxed)
    }

    /// The most bytes it gives.
    #[must_use]
    pub fn limit(&self) -> usize {
        self.limit
    }
}

/// Bytes charged to a mod's heap for what the host keeps of it (a call's arguments, an answer, an event's data
/// waiting in the together service): given back when dropped, from any thread.
#[derive(Debug)]
#[must_use = "dropping it gives the bytes back at once"]
pub struct HeapCharge {
    counter: Arc<HeapCounter>,
    bytes: usize,
}

impl HeapCharge {
    /// `bytes` charged to `counter`: `None` when they do not fit.
    pub fn take(counter: &Arc<HeapCounter>, bytes: usize) -> Option<Self> {
        counter.charge(bytes).then(|| Self { counter: Arc::clone(counter), bytes })
    }

    /// How many bytes it holds.
    #[must_use]
    pub fn bytes(&self) -> usize {
        self.bytes
    }
}

impl Drop for HeapCharge {
    fn drop(&mut self) {
        self.counter.uncharge(self.bytes);
    }
}

/// What the engine running the call lends the service: making the call's promise, calling back the script, its
/// mod's heap and faults.
pub trait CallHost {
    /// The promise of the running asynchronous call (one per call).
    fn promise(&mut self) -> Promise;
    /// Calls a callback argument of the running call now, with no argument (dev.keep's init): its result as JSON.
    fn call_now(&mut self, cb: CallbackId) -> ApiResult<Value>;
    /// Keeps a callback argument past the call (a timer's), until it is released.
    fn keep(&mut self, cb: CallbackId);
    /// Lets a kept callback go: it is never called again.
    fn release(&mut self, cb: CallbackId);
    /// `bytes` counted against the calling mod's heap, `None` when they do not fit: what a service keeps of the call
    /// past it (a call's arguments, an event's data), given back when the charge is dropped.
    fn charge(&mut self, bytes: usize) -> Option<HeapCharge>;
    /// A fault of the calling mod's (`at` where, `what` happened), counted as a thrown error is, without throwing.
    fn fault(&mut self, at: &str, what: &str);
    /// The running call's result is the value `dev.keep` keeps under `key`: the engine hands back the same object to
    /// this instance's later calls of that key, and reads it back as JSON at a reload
    /// ([`crate::script::ScriptHost::take_kept`]).
    fn kept_as(&mut self, key: &str) {
        let _ = key;
    }
}

/// One call into the API.
pub struct CallCx<'a> {
    main: Option<&'a MainThread>,
    /// The mod that calls.
    pub mod_id: &'a ModId,
    /// Where its code runs.
    pub context: Context,
    /// What the engine lends the call.
    pub host: &'a mut dyn CallHost,
    /// Set by a service whose result is the same, for the rest of the frame, for every call that gets this number
    /// (`actors.list`): the engine keeps the script value it made of it, and gives it again.
    pub result_key: u64,
}

impl<'a> CallCx<'a> {
    /// A call from the main thread (a mod's callback, at a serial phase).
    pub fn on_main(main: &'a MainThread, mod_id: &'a ModId, host: &'a mut dyn CallHost) -> Self {
        Self { main: Some(main), mod_id, context: Context::Mod, host, result_key: 0 }
    }

    /// A call from another context (a worker's thread, the content stage).
    pub fn elsewhere(context: Context, mod_id: &'a ModId, host: &'a mut dyn CallHost) -> Self {
        Self { main: None, mod_id, context, host, result_key: 0 }
    }

    /// The main thread's token: `ContextError` when the call is not on it.
    pub fn main(&self) -> ApiResult<&'a MainThread> {
        self.main.ok_or_else(|| ApiError::context(format!("this call is for the mod's own script, not its {}", self.context.name())))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_charge_past_the_limit_is_refused_and_leaves_nothing() {
        let h = HeapCounter::new(100);
        assert!(h.charge(60));
        assert!(!h.charge(41));
        assert_eq!(h.used(), 60);
        assert!(h.charge(40));
        assert_eq!(h.used(), 100);
        h.uncharge(100);
        assert_eq!(h.used(), 0);
        assert!(!h.charge(usize::MAX));
    }

    #[test]
    fn a_heap_charge_gives_its_bytes_back_when_dropped() {
        let h = HeapCounter::new(100);
        let c = HeapCharge::take(&h, 70).expect("fits");
        assert_eq!((c.bytes(), h.used()), (70, 70));
        assert!(HeapCharge::take(&h, 31).is_none());
        drop(c);
        assert_eq!(h.used(), 0);
    }
}
