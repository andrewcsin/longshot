//! `mod vendor`: the npm packages a mod imports copied into vendor/, its imports rewritten.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// Runs `mod vendor`.
pub(crate) fn run(_args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
