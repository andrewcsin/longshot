//! `mod run`: the dev loop: play the profile with this mod linked in, reload on change.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// Runs `mod run`.
pub(crate) fn run(_args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
