//! The game's test mode: `longshot/testing` (its runner's module) comes with the test mode's commit.

use crate::qjs::{JsResult, ModuleDef};
use crate::runtime::ModState;

/// `longshot/testing`, for a runner alone.
pub(crate) fn module(m: &ModState) -> JsResult<ModuleDef> {
    Err(m.cx.throw_reference("import \"longshot/testing\": the test runner's module (the game's test mode)"))
}
