//! Build e0f3ccfa's field offsets and registers the ported functions read (docs/dev/reference/hooks.md: a callback
//! naming an address or an offset belongs to the build whose table names its site; a second build's table brings its
//! own values for these). One block a ported group, in the order the groups were ported.

pub mod binds;
pub mod compute;
pub mod compute_f110;
pub mod compute_f203;
pub mod compute_f86;
pub mod helpers;
