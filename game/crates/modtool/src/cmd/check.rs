//! `mod check`: the manifest, the TypeScript compile (oxc, as the game does), lint, sites, assets, permissions; --types runs tsgo too.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// Runs `mod check`.
pub(crate) fn run(_args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
