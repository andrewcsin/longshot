//! The fake game's side of the mods' UI: the renderer's part (the snapshots the UI service publishes, the player's
//! events it takes), and each batch the service applied, mirrored to the test's side, which reads the mod's tree as the
//! mod wrote it (its props by their names) with the fake game's readers (`fake.js`).

use std::cell::RefCell;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use api::Value;
use api::call::CallCx;
use api::error::ApiResult;
use api::services::Services;
use api::services::host::UiSink;
use api::services::ui::UiEvent;
use api::services::ui::snapshot::Snapshot;
use script::{NativeGroup, NativeSpec};

thread_local! {
    /// The batches applied on this thread since the test's side last took them: the mod's id and the batch's text.
    static BATCHES: RefCell<Vec<(String, String)>> = const { RefCell::new(Vec::new()) };
}

/// The batches applied since the last call, in order.
pub fn take_batches() -> Vec<(String, String)> {
    BATCHES.with(|b| std::mem::take(&mut *b.borrow_mut()))
}

/// The op the fake game's view takes for a mod that stopped: its trees taken down, as the game's host drops a stopped
/// mod's UI (`Services::ui_gone`). Not one of the mod's commits.
pub const GONE: &str = "[[\"gone\"]]";

/// A mod stopped: its trees go from the test's view at its next look.
pub fn gone(id: &str) {
    BATCHES.with(|b| b.borrow_mut().push((id.to_owned(), GONE.to_owned())));
}

/// Every batch left behind by a game before this one, dropped.
pub fn clear_batches() {
    BATCHES.with(|b| b.borrow_mut().clear());
}

/// The game's native members, `longshot/ui`'s `commit` mirrored: what the fake game's engine is made with.
pub fn natives() -> &'static [NativeSpec] {
    static N: OnceLock<Vec<NativeSpec>> = OnceLock::new();
    N.get_or_init(|| {
        script::NATIVES
            .iter()
            .map(
                |n| {
                    if n.group == NativeGroup::Ui && n.name == "commit" {
                        NativeSpec { call: commit, ..*n }
                    } else {
                        *n
                    }
                },
            )
            .collect()
    })
}

/// The game's `commit`, and its batch kept for the test's side when the service applied it.
fn commit(s: &Services, cx: &mut CallCx<'_>, args: &[Value]) -> ApiResult<Value> {
    let Some(game) = script::NATIVES.iter().find(|n| n.group == NativeGroup::Ui && n.name == "commit") else {
        return Ok(Value::Bool(false));
    };
    let r = (game.call)(s, cx, args);
    if let (Ok(Value::Bool(true)), Some(Value::String(text))) = (&r, args.first()) {
        let id = cx.mod_id.to_string();
        BATCHES.with(|b| b.borrow_mut().push((id, text.clone())));
    }
    r
}

/// The renderer as the fake game stands in for it: the last snapshot kept, the player's events queued by the test.
#[derive(Debug, Default)]
pub struct FakeRenderer {
    last: Mutex<Option<Arc<Snapshot>>>,
    events: Mutex<Vec<UiEvent>>,
}

impl FakeRenderer {
    /// The last snapshot the service published.
    pub fn last(&self) -> Option<Arc<Snapshot>> {
        self.last.lock().unwrap_or_else(PoisonError::into_inner).clone()
    }

    /// An event of the player's, for the service's next frame.
    pub fn post(&self, e: UiEvent) {
        self.events.lock().unwrap_or_else(PoisonError::into_inner).push(e);
    }
}

impl UiSink for FakeRenderer {
    fn publish(&self, s: Arc<Snapshot>) {
        *self.last.lock().unwrap_or_else(PoisonError::into_inner) = Some(s);
    }

    fn take_events(&self) -> Vec<UiEvent> {
        std::mem::take(&mut *self.events.lock().unwrap_or_else(PoisonError::into_inner))
    }
}
