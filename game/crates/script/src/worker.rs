//! A mod's workers: the pool comes with the workers' commit.

use crate::qjs::{JsResult, Val};
use crate::runtime::ModState;

/// The workers' native members of the together source.
pub(crate) fn define(_m: &ModState, _native: &Val) -> JsResult<()> {
    Ok(())
}
