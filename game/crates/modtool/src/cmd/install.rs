//! `mod install`, `mod update` and `mod remove`: a mod from a source into the store, its content hash checked; the
//! launcher calls these.

use std::ffi::OsString;

use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::out::Out;

/// What the command does.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Op {
    Install,
    Update,
    Remove,
}

/// Runs `mod install`, `mod update` or `mod remove`.
pub(crate) fn run(_op: Op, _args: &[OsString], _cx: &BuilderCx<'_>, _out: &mut Out) -> Result<()> {
    Err(Error::Failed("not built yet".into()))
}
