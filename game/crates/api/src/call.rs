//! A call into the API: who makes it, from where, and what the engine lends the service for it.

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

/// What the engine running the call lends the service: making the call's promise, calling back the script.
pub trait CallHost {
    /// The promise of the running asynchronous call (one per call).
    fn promise(&mut self) -> Promise;
    /// Calls a callback argument of the running call now, with no argument (dev.keep's init): its result as JSON.
    fn call_now(&mut self, cb: CallbackId) -> ApiResult<Value>;
    /// Keeps a callback argument past the call (a timer's), until it is released.
    fn keep(&mut self, cb: CallbackId);
    /// Lets a kept callback go: it is never called again.
    fn release(&mut self, cb: CallbackId);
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
