//! How the loader runs script mods without depending on an interpreter: the `script` crate implements
//! [`ScriptHost`], and `longshot-game` hands it to the runtime.

use game_sites::MainThread;

use crate::call::ModId;
use crate::services::Services;
use crate::value::{CallbackId, Handle, Value};

/// A script mod the loader starts: its id, its folder and its entry module, and its manifest's text.
#[derive(Debug, Clone)]
pub struct ScriptMod {
    /// Its id.
    pub id: ModId,
    /// Its folder: modules are read from it only.
    pub root: std::path::PathBuf,
    /// Its entry module, a path inside the folder.
    pub entry: String,
    /// Whether it is a system mod the build's table trusts (its faults are logged as errors).
    pub system: bool,
}

/// Why a script mod did not start.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{0}")]
pub struct StartError(pub String);

/// The engine side of script mods, as the loader drives it, all on the main thread.
pub trait ScriptHost {
    /// Starts a mod: its runtime made and its entry run within its budget.
    fn start(&mut self, main: &MainThread, services: &mut Services, m: &ScriptMod) -> Result<(), StartError>;
    /// The frame begins: the budgets of a frame start.
    fn frame_begin(&mut self, main: &MainThread, frame: u64);
    /// An event fired, to every running mod subscribed (or only `to`'s), in load order.
    fn fire(&mut self, main: &MainThread, services: &mut Services, event: u16, payload: &Value, to: Option<&ModId>);
    /// The answers settled since the last frame handed to their scripts.
    fn settle(&mut self, main: &MainThread, services: &mut Services);
    /// The frame ends: the garbage collector, the frame's budget, the published numbers.
    fn frame_end(&mut self, main: &MainThread);
    /// Stops a mod; its runtime is destroyed outside its own callbacks.
    fn stop(&mut self, main: &MainThread, id: &ModId, why: &str);
    /// The mods that stopped themselves (faults) since the last call, with why.
    fn reap(&mut self, main: &MainThread) -> Vec<(ModId, String)>;

    // ---- what the services' frame needs of the engine ----
    //
    // Each has a default that does nothing, so an engine that has not taken them yet still builds; the services then
    // see no subscriber and no live callback, and their watches stay off.

    /// An event of one handle (an `Action`'s `pressed`): only that handle's subscribers, mod by mod in load order.
    fn fire_handle(&mut self, main: &MainThread, services: &mut Services, event: u16, handle: Handle, payload: &Value) {
        let _ = (main, services, event, handle, payload);
    }

    /// A filter's round over a draft: each mod's subscribers in load order, then the exclusive one; the draft as the
    /// last left it, or `None` when one cancelled.
    fn filter(&mut self, main: &MainThread, services: &mut Services, filter: u16, draft: Value) -> Option<Value> {
        let _ = (main, services, filter);
        Some(draft)
    }

    /// How many live subscriptions a filter has, all mods together.
    fn filter_subscribed(&self, filter: u16) -> usize {
        let _ = filter;
        0
    }

    /// Each running mod's live subscription to an event (a mod once per subscription), with the filter it gave
    /// (`None`: none): what a service watches the game for.
    fn subscriptions(&self, event: u16) -> Vec<(ModId, Option<Value>)> {
        let _ = event;
        Vec::new()
    }

    /// A kept callback of a mod's (a timer's, a hook's listener, an answer hook) called now with `args`, under the
    /// callback budget (`at` names it in a fault): its result, or `None` when it is gone, threw or ran out of time
    /// (the engine faults the mod as for any callback).
    fn call_kept(&mut self, main: &MainThread, services: &mut Services, id: &ModId, cb: CallbackId, args: &[Value], at: &str) -> Option<Value> {
        let _ = (main, services, id, cb, args, at);
        None
    }

    /// Whether a mod's callback is still kept (its subscription not ended).
    fn callback_live(&self, id: &ModId, cb: CallbackId) -> bool {
        let _ = (id, cb);
        false
    }

    /// A mod's kept callback let go: never called again.
    fn release_callback(&mut self, id: &ModId, cb: CallbackId) {
        let _ = (id, cb);
    }

    /// What arrives for a mod (another mod's event, a registry's change, a socket's message) delivered to the
    /// together source's `onDeliver`: `kind` and the values.
    fn deliver(&mut self, main: &MainThread, services: &mut Services, id: &ModId, kind: &str, args: &[Value]) {
        let _ = (main, services, id, kind, args);
    }
}
