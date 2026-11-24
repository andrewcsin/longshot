//! `mod test`: the mod's tests, headless in the real script engine with Rust fakes of the game.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// Runs `mod test`.
pub(crate) fn run(_args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
