//! What Discord's status reads from the game (host/discord_rpc.c's `activity_now`, over host/hos_main.c's
//! `oot_map_refresh`): the map and the place it is, Link's age, whether he is in a map at all, and his life, most life
//! and rupees. The status itself (its template, its lines, the IPC) is the `discord` script system mod's.
//!
//! The Gold Skulltula tokens and the pieces of heart are the player service's (a call into the game counts the
//! pouch; [`super::hearts`] has the containers the pieces need).

use crate::flags::{FlagKind, GameData};
use crate::layout::sysmods::discord as layout;

/// The player is in a map while one is known and Link's update ran within this (90 s: the pause menu, a long
/// cutscene, keep it).
pub const IN_MAP_NS: i64 = 90_000_000_000;

/// Whether the player is in a map (`discord_in_map`): a map is known, and Link's update ran within [`IN_MAP_NS`]
/// (`link_seen_ns` 0: never).
#[must_use]
pub fn in_map(map_known: bool, link_seen_ns: i64, now_ns: i64) -> bool {
    map_known && link_seen_ns != 0 && now_ns - link_seen_ns < IN_MAP_NS
}

/// Life in quarter hearts as the status writes it (`discord_hearts_text`): `"2.75"`, in plain digits; `None` for a
/// life not known (below 0).
#[must_use]
pub fn hearts_text(quarters: i32) -> Option<String> {
    const PARTS: [&str; 4] = ["", ".25", ".5", ".75"];
    let q = usize::try_from(quarters).ok()?;
    Some(format!("{}{}", q / 4, PARTS[q % 4]))
}

/// The game as the status reads it, at one moment.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Snapshot {
    /// The map's name (`Sequence_CurrentBanc`), `None` before the game has one.
    pub map: Option<String>,
    /// The place it is, in English ([`super::area_names::area_name`]).
    pub area: Option<String>,
    /// Link is the child (a flag not found reads as the adult, as the game's getter did).
    pub child: bool,
    /// A map is loading (a flag not found reads as not).
    pub loading: bool,
    /// An event (a cutscene, a map change's) is playing.
    pub event: bool,
    /// Link's life, quarter hearts (`None`: not known).
    pub life: Option<i32>,
    /// His most life, quarter hearts.
    pub max_life: Option<i32>,
    /// His rupees.
    pub rupees: Option<i32>,
}

/// An Int flag the status shows: `None` when not found or out of 0 to 99999.
fn stat(data: GameData, hash: u32) -> Option<i32> {
    data.number(FlagKind::Int, hash).filter(|v| (0..100_000).contains(v)).and_then(|v| i32::try_from(v).ok())
}

impl Snapshot {
    /// Reads it from the game's flags (`oot_map_refresh`'s reads): `None` before the game data has a map name.
    #[must_use]
    pub fn read(data: Option<GameData>) -> Option<Self> {
        let data = data?;
        let map = data.text(layout::CURRENT_MAP).filter(|m| !m.is_empty())?;
        Some(Snapshot {
            area: super::area_names::area_name(&map),
            map: Some(map),
            child: data.bool(layout::CHILD).unwrap_or(false),
            loading: data.bool(layout::LOADING).unwrap_or(false),
            event: super::event_running(),
            life: stat(data, layout::LIFE),
            max_life: stat(data, layout::MAX_LIFE),
            rupees: stat(data, layout::RUPEES),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn in_a_map_while_link_was_seen() {
        assert!(!in_map(true, 0, 10), "never seen");
        assert!(in_map(true, 5, 10));
        assert!(!in_map(true, 5, 5 + IN_MAP_NS));
        assert!(!in_map(false, 5, 10));
    }

    #[test]
    fn hearts_in_plain_digits() {
        assert_eq!(hearts_text(11).as_deref(), Some("2.75"));
        assert_eq!(hearts_text(12).as_deref(), Some("3"));
        assert_eq!(hearts_text(-1), None);
    }
}
