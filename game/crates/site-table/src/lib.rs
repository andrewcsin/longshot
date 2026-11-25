//! The hook sites' tables (docs/dev/reference/hooks.md, the format), read and checked: each site's definition joined
//! with where it is in a build, every rule of the format checked before anything is placed, and the host's list
//! (`game/sites.def`). The lifter (`sites`) places what this reads; game-sites' `build.rs` makes the game side's slots
//! from it, so both read the tables one way.
//!
//! - [`table`]: the format, [`parse_definitions`], [`parse_locations`], [`join`], [`check_site`], [`Site`];
//! - [`signature`]: [`Signature`], a few instruction words with masked nibbles or bits;
//! - [`host`]: [`HostList`], the host's list.
//!
//! Nothing here reads the game: it reads the tables' text only.

pub mod host;
pub mod signature;
pub mod table;

#[cfg(any(test, feature = "fixtures"))]
pub mod fixtures;

pub use host::{HostList, HostValue};
pub use signature::{MAX_WORDS, MaskedWord, Signature};
pub use table::{
    Anchor, AnchorKind, Arg, ArgType, CodeSite, End, Fingerprint, Form, Guard, Kind, Part, RegClass, Returns, Rule,
    RuleUse, Shape, Site, TABLE_TYPE, TableError, Thread, check_site, function_address, ident, is_name, join,
    parse_definitions, parse_locations, table_readers,
};
