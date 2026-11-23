//! TypeScript in the game: not in this build yet (the next commit brings `script::ts`, oxc called from Rust).

use crate::qjs::{JsResult, Val};
use crate::runtime::ModState;

/// A runtime helper's module source by its specifier, or `None`.
#[must_use]
pub fn helper(_name: &str) -> Option<&'static str> {
    None
}

/// A TypeScript module compiled for `m`: refused in this build.
pub(crate) fn compile_for(m: &ModState, name: &str, _src: &str) -> JsResult<Val> {
    Err(m.cx.throw_syntax(&format!("{}: TypeScript is not compiled in this build", &name[1..])))
}
