//! Sprint and walk, a system mod (`system/sprint-walk`): Link sprints without rolling while Sprint is held or toggled
//! (ported from `host/oot_sprint.c`, thegrandao's #196), and the Walk key walks him on the keyboard (`host/nn_hid.c`'s
//! walk, #1633). Its rows are the Controls tab's Sprint, Walk mode and Walk speed ([`settings`]).

pub mod machine;
pub mod settings;
pub mod walk;

pub use machine::{Blocked, InputRead, Said, Sprint, Why};
pub use walk::{WalkChange, WalkKey, move_keys_stick, walk_percent};
