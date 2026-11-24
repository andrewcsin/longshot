//! `mod publish`: lint, pack or pin the commit, and the repo entry.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// Runs `mod publish`.
pub(crate) fn run(_args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
