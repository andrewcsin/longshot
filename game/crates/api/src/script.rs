//! How the loader runs script mods without depending on an interpreter: the `script` crate implements
//! [`ScriptHost`], and `longshot-game` hands it to the runtime.

use game_sites::MainThread;

use crate::call::ModId;
use crate::services::Services;
use crate::value::Value;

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
}
