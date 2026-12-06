//! What a DualSense's R2 stands for: the item Link holds on ZR and its ammunition, read for the host's game-aware
//! triggers (`game_trigger_state`; host/rumble_renhdrum.c hands them to RenHDrum's trigger director, which does the
//! rest: the draw, the shot, the empty quiver, the strike).
//!
//! Read-only, bounded guest reads, any thread (the host's pad poll). `None` is "let both triggers go": no Link in play
//! (a load, the title screen), the pause menu or a panel page, or a wait for the ocarina's notes.
//!
//! Also the Hookshot's two optional controls on the same read ([`Assist`]): they change what the game is given, and are
//! off unless the player turns them on.
//!
//! Ported from RenHDrum's reference patch for Longshot (github.com/trzz1214/RenHDrum,
//! integrations/recomp-c/reference/longshot-reference.patch; GPL-3.0-or-later): the item codes, and the Hookshot controls' thresholds and rules.

use crate::flags::{FlagKind, GameData};
use crate::layout::player as layout;
use crate::video::{NoteWait, note_wait};

/// RenHDrum's item kinds (`include/renhdrum.h`'s `RENHDRUM_ITEM_*`): what the director does for each.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Item {
    /// Nothing R2 has a feel for: the triggers follow the vibration alone.
    #[default]
    None = 0,
    /// The slingshot and the bow: the pull draws, letting go shoots.
    Bow = 1,
    /// The Hookshot and Longshot: a notch to aim at, a shot at the end.
    AimTool = 2,
    /// Din's Fire: follows the game's vibration.
    Spell = 3,
    /// The Megaton Hammer: heavy, then the strike.
    Heavy = 4,
}

/// The item on ZR as R2 knows it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Aim {
    /// Its kind.
    pub item: Item,
    /// Its ammunition; `None` when it has none or it was not read.
    pub ammo: Option<i64>,
}

/// Counts Link's hits from one look at his life to the next: what L2 pulses on.
#[derive(Debug, Default)]
pub struct Hits {
    life: Option<i64>,
    count: u32,
}

impl Hits {
    /// Nothing seen yet.
    #[must_use]
    pub const fn new() -> Self {
        Self { life: None, count: 0 }
    }

    /// The hits so far, with `life` now (quarter hearts; `None` out of play, which forgets it, so a loaded save with
    /// less life is no hit). A fall that leaves some is one.
    pub fn note(&mut self, life: Option<i64>) -> u32 {
        if let (Some(before), Some(now)) = (self.life, life)
            && now < before
            && now > 0
        {
            self.count = self.count.wrapping_add(1);
        }
        self.life = life;
        self.count
    }
}

/// The game's codes for the item on ZR (the word at `layout::ZR_ITEM`).
mod code {
    pub const SLINGSHOT: u32 = 0x04;
    pub const HOOKSHOT: u32 = 0x05;
    pub const LONGSHOT: u32 = 0x06;
    pub const HAMMER: u32 = 0x07;
    pub const DINS_FIRE: u32 = 0x0a;
    pub const BOW: u32 = 0x1e;
    pub const FIRE_ARROW: u32 = 0x2e;
    pub const ICE_ARROW: u32 = 0x2f;
    pub const LIGHT_ARROW: u32 = 0x30;
}

const ARROWS: &[u8] = b"PouchData.Item_Arrow_Normal.StockNum";
const SEEDS: &[u8] = b"PouchData.Item_DekuSeed.StockNum";

/// What a code stands for, and the pouch's count it shoots from.
fn kind(code: u32) -> (Item, Option<&'static [u8]>) {
    match code {
        code::SLINGSHOT => (Item::Bow, Some(SEEDS)),
        code::BOW | code::FIRE_ARROW | code::ICE_ARROW | code::LIGHT_ARROW => (Item::Bow, Some(ARROWS)),
        code::HOOKSHOT | code::LONGSHOT => (Item::AimTool, None),
        code::HAMMER => (Item::Heavy, None),
        code::DINS_FIRE => (Item::Spell, None),
        _ => (Item::None, None),
    }
}

/// The code of the item on ZR in the Link whose actor this is.
fn zr_code(actor: u64) -> Option<u32> {
    let components = layout::COMPONENTS.read(actor)?;
    let player = layout::COMPONENTS_PLAYER.read(components)?;
    layout::ZR_ITEM.read(player)
}

/// R2 now (see the module's notes). A mod's usable item on ZR has no feel of its own.
#[must_use]
pub fn read() -> Option<Aim> {
    let actor = crate::player::actor()?;
    if note_wait() == NoteWait::Buttons || crate::menus::up_now() {
        return None;
    }
    let Some(code) = zr_code(actor).filter(|_| !crate::equipment::custom_selected()) else {
        return Some(Aim::default());
    };
    let (item, stock) = kind(code);
    let ammo = stock.and_then(|name| GameData::current()?.number(FlagKind::Int, crate::flags::hash(name)));
    Some(Aim { item, ammo })
}

/// How far R2 is pulled, 0 to 1000: at or under this, let go.
const PULL_FREE: u32 = 30;
/// A pull seen between these was an analog trigger's: a digital ZR jumps to 1000 and never fires deep.
const PULL_ANALOG: std::ops::RangeInclusive<u32> = 100..=800;
/// Squeezed this far, the Hookshot fires.
const PULL_DEEP: u32 = 950;
/// ZR must have been held this long before a squeeze can fire it. The game reads the pad once per game input read (16
/// to 33 ms), so a squeeze that crosses [`PULL_DEEP`] between two reads, as a quick full pull at the Trigger threshold's
/// 90% does, would otherwise fire on the very read ZR goes down, before the game has seen ZR held, and the Hookshot
/// would never aim.
const FIRE_AFTER_NS: i64 = 50_000_000;
/// ZR held at least this long before letting go cancels the aim (a tap is not one).
const CANCEL_AFTER_NS: i64 = 250_000_000;
/// The cancel: ZR and B held to here, then ZR alone to [`CANCEL_END_NS`], then the player's buttons again.
const CANCEL_B_NS: i64 = 100_000_000;
const CANCEL_END_NS: i64 = 150_000_000;

/// One read of the controller, as [`Assist::apply`] sees it.
#[derive(Debug, Clone, Copy, Default)]
pub struct Read {
    /// When.
    pub now_ns: i64,
    /// The Hookshot or Longshot is on ZR, in play.
    pub hookshot: bool,
    /// R2's pull, 0 to 1000.
    pub pull: u32,
    /// The player holds ZR.
    pub zr: bool,
    /// "Squeeze to fire" is on.
    pub deep_fire: bool,
    /// "Let go to cancel" is on.
    pub cancel: bool,
}

/// What the game is to be given in place of the player's ZR and B.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Give {
    /// The player's own buttons.
    Own,
    /// ZR let go though it is held: the Hookshot fires.
    LetGo,
    /// ZR held though it is let go, and B pressed: the aim is cancelled.
    CancelPress,
    /// ZR still held, B let go: the end of the cancel.
    CancelEnd,
}

/// The Hookshot's controls from one read to the next.
#[derive(Debug, Default)]
pub struct Assist {
    analog: bool,
    fired: bool,
    zr: bool,
    zr_since: i64,
    /// A squeeze past [`PULL_DEEP`] seen while ZR is held, before [`FIRE_AFTER_NS`]: it fires once the wait is over,
    /// though the pull has eased back since. Forgotten when ZR is let go or pressed again, and on a read without the
    /// Hookshot or Squeeze to fire (a pause or another item meanwhile).
    squeezed: bool,
    cancel_at: Option<i64>,
}

impl Assist {
    /// What to give the game for this read. Squeeze to fire: past [`PULL_DEEP`] after an analog pull, and only once ZR
    /// has been held [`FIRE_AFTER_NS`] (the game must see ZR held on a few reads first; a squeeze during the wait fires
    /// at its end, though eased back), ZR is let go for the game until the player lets go of it too. Let go to cancel:
    /// ZR held a while, never squeezed to fire, then let go, becomes ZR held with B pressed.
    pub fn apply(&mut self, r: Read) -> Give {
        let released = self.zr && !r.zr;
        if r.zr && !self.zr {
            self.zr_since = r.now_ns;
            self.squeezed = false;
            self.cancel_at = None;
        }
        self.zr = r.zr;
        if r.pull <= PULL_FREE {
            self.analog = false;
        } else if PULL_ANALOG.contains(&r.pull) {
            self.analog = true;
        }
        let was_fired = self.fired;
        if !r.zr || !r.hookshot || !r.deep_fire {
            self.squeezed = false;
        } else if self.analog && r.pull >= PULL_DEEP {
            self.squeezed = true;
        }
        if !r.zr {
            self.fired = false;
        } else if self.squeezed && r.now_ns - self.zr_since >= FIRE_AFTER_NS {
            self.fired = true;
        }
        if !r.hookshot {
            // (a pause opened after firing: ZR stays let go until the player lets go, or it would be a fresh press)
            self.cancel_at = None;
            return if self.fired { Give::LetGo } else { Give::Own };
        }
        if r.cancel && released && !was_fired && r.now_ns - self.zr_since >= CANCEL_AFTER_NS {
            self.cancel_at = Some(r.now_ns);
        }
        match self.cancel_at.map(|at| r.now_ns - at) {
            Some(dt) if dt < CANCEL_B_NS => return Give::CancelPress,
            Some(dt) if dt < CANCEL_END_NS => return Give::CancelEnd,
            _ => self.cancel_at = None,
        }
        if self.fired { Give::LetGo } else { Give::Own }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_fall_in_life_is_one_hit_and_a_load_is_none() {
        let mut h = Hits::new();
        assert_eq!(h.note(Some(12)), 0);
        assert_eq!(h.note(Some(8)), 1);
        assert_eq!(h.note(Some(12)), 1, "healed");
        assert_eq!(h.note(None), 1);
        assert_eq!(h.note(Some(4)), 1, "another save, loaded");
        assert_eq!(h.note(Some(0)), 1, "the last blow: no pulse");
    }

    fn read_at(ms: i64, pull: u32, zr: bool) -> Read {
        Read { now_ns: ms * 1_000_000, hookshot: true, pull, zr, deep_fire: true, cancel: true }
    }

    #[test]
    fn a_squeeze_past_the_notch_fires_while_held_and_only_for_an_analog_trigger() {
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(0, 400, true)), Give::Own);
        assert_eq!(a.apply(read_at(10, 1000, true)), Give::Own, "not before FIRE_AFTER_NS");
        assert_eq!(a.apply(read_at(50, 1000, true)), Give::LetGo);
        assert_eq!(a.apply(read_at(500, 700, true)), Give::LetGo, "until ZR is let go");
        assert_eq!(a.apply(Read { hookshot: false, ..read_at(550, 700, true) }), Give::LetGo, "a pause meanwhile");
        assert_eq!(a.apply(read_at(600, 0, false)), Give::Own, "it fired: no cancel");
        // a digital trigger jumps to the end
        let mut d = Assist::default();
        assert_eq!(d.apply(read_at(0, 1000, true)), Give::Own);
    }

    #[test]
    fn a_digital_trigger_held_past_the_wait_never_fires() {
        // (a digital ZR jumps straight to 1000, never through PULL_ANALOG, so it is never a squeeze to fire)
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(10_000, 0, false)), Give::Own);
        assert_eq!(a.apply(read_at(10_010, 1000, true)), Give::Own, "ZR given to the game");
        assert_eq!(a.apply(read_at(10_080, 1000, true)), Give::Own, "a digital trigger: never squeezed to fire");
    }

    #[test]
    fn letting_go_of_a_held_aim_cancels_it_and_a_tap_does_not() {
        let mut a = Assist::default();
        a.apply(read_at(0, 500, true));
        assert_eq!(a.apply(read_at(400, 0, false)), Give::CancelPress);
        assert_eq!(a.apply(read_at(520, 0, false)), Give::CancelEnd);
        assert_eq!(a.apply(read_at(560, 0, false)), Give::Own);
        a.apply(read_at(1000, 500, true));
        assert_eq!(a.apply(read_at(1100, 0, false)), Give::Own, "a tap");
        // another item, or both off: the player's buttons
        let mut o = Assist::default();
        o.apply(Read { hookshot: false, ..read_at(0, 500, true) });
        assert_eq!(o.apply(Read { hookshot: false, ..read_at(400, 0, false) }), Give::Own);
        let mut off = Assist::default();
        off.apply(Read { deep_fire: false, cancel: false, ..read_at(0, 500, true) });
        assert_eq!(off.apply(Read { deep_fire: false, cancel: false, ..read_at(10, 1000, true) }), Give::Own);
        assert_eq!(off.apply(Read { deep_fire: false, cancel: false, ..read_at(400, 0, false) }), Give::Own);
    }

    #[test]
    fn a_squeeze_that_goes_deep_as_zr_goes_down_waits_for_zr_to_have_been_held() {
        // (the reviewer's case: an analog read, then a full squeeze between two reads: ZR goes down already past
        // PULL_DEEP, and without a wait a let-go would fire on the very read the game first sees ZR held)
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(0, 500, false)), Give::Own);
        assert_eq!(
            a.apply(read_at(16, 960, true)),
            Give::Own,
            "ZR given to the game, not fired on the read it goes down"
        );
        assert_eq!(a.apply(read_at(66, 960, true)), Give::LetGo, "held past FIRE_AFTER_NS, it fires");
    }

    #[test]
    fn a_squeeze_far_from_zero_still_waits_for_zr_to_have_been_held() {
        // (a gate on absolute time, or one that never records when ZR went down, lets go on the read ZR does)
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(10_000, 500, false)), Give::Own);
        assert_eq!(
            a.apply(read_at(10_016, 960, true)),
            Give::Own,
            "ZR given to the game, not fired on the read it goes down"
        );
        assert_eq!(a.apply(read_at(10_040, 960, true)), Give::Own, "under FIRE_AFTER_NS");
        assert_eq!(a.apply(read_at(10_066, 960, true)), Give::LetGo, "held past FIRE_AFTER_NS, it fires");
    }

    #[test]
    fn a_squeeze_during_the_wait_fires_at_its_end_though_eased_back() {
        // (deep before FIRE_AFTER_NS, under PULL_DEEP after it: neither read alone fires)
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(10_000, 400, true)), Give::Own, "ZR down, an analog pull");
        assert_eq!(a.apply(read_at(10_010, 960, true)), Give::Own, "deep, under FIRE_AFTER_NS");
        assert_eq!(a.apply(read_at(10_030, 900, true)), Give::Own, "eased back, still waiting");
        assert_eq!(a.apply(read_at(10_050, 900, true)), Give::LetGo, "held FIRE_AFTER_NS: the squeeze fires");
        assert_eq!(a.apply(read_at(10_100, 900, true)), Give::LetGo, "until ZR is let go");
        assert_eq!(a.apply(read_at(10_400, 0, false)), Give::Own, "it fired: no cancel");
    }

    #[test]
    fn a_squeeze_let_go_during_the_wait_is_forgotten() {
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(10_000, 400, true)), Give::Own);
        assert_eq!(a.apply(read_at(10_010, 960, true)), Give::Own, "deep, under FIRE_AFTER_NS");
        assert_eq!(a.apply(read_at(10_030, 900, true)), Give::Own);
        assert_eq!(a.apply(read_at(10_040, 0, false)), Give::Own, "let go in the wait: neither fired nor cancelled");
        assert_eq!(a.apply(read_at(10_060, 0, false)), Give::Own, "nor later");
        // a fresh press fires only on a squeeze of its own
        assert_eq!(a.apply(read_at(11_000, 400, true)), Give::Own);
        assert_eq!(a.apply(read_at(11_060, 700, true)), Give::Own, "held past the wait, never deep");
        assert_eq!(a.apply(read_at(11_200, 700, true)), Give::Own);
        assert_eq!(a.apply(read_at(11_300, 960, true)), Give::LetGo, "its own squeeze");
    }

    #[test]
    fn a_squeeze_during_the_wait_is_forgotten_on_a_read_without_the_hookshot_or_squeeze_to_fire() {
        let pause = Read { hookshot: false, ..read_at(10_020, 900, true) };
        let off = Read { deep_fire: false, ..read_at(10_020, 900, true) };
        for between in [pause, off] {
            let mut a = Assist::default();
            assert_eq!(a.apply(read_at(10_000, 400, true)), Give::Own);
            assert_eq!(a.apply(read_at(10_010, 960, true)), Give::Own, "deep, under FIRE_AFTER_NS");
            assert_eq!(a.apply(between), Give::Own, "a pause, another item or Squeeze to fire off meanwhile");
            assert_eq!(a.apply(read_at(10_050, 900, true)), Give::Own, "back, held past the wait: not fired");
            assert_eq!(a.apply(read_at(10_200, 900, true)), Give::Own);
        }
    }

    #[test]
    fn a_slow_squeeze_still_fires_once_zr_has_been_held() {
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(0, 400, true)), Give::Own);
        assert_eq!(a.apply(read_at(100, 700, true)), Give::Own, "not deep yet");
        assert_eq!(a.apply(read_at(200, 960, true)), Give::LetGo, "past the wait and the deep point");
    }

    #[test]
    fn a_press_shorter_than_the_fire_wait_neither_fires_nor_cancels() {
        let mut a = Assist::default();
        assert_eq!(a.apply(read_at(0, 500, false)), Give::Own);
        assert_eq!(a.apply(read_at(16, 960, true)), Give::Own, "ZR given to the game");
        assert_eq!(a.apply(read_at(40, 960, true)), Give::Own, "under FIRE_AFTER_NS");
        const HELD_MS: i64 = 45 - 16;
        assert!(HELD_MS * 1_000_000 < CANCEL_AFTER_NS, "the test's let-go is a tap for the cancel rule");
        assert_eq!(a.apply(read_at(45, 0, false)), Give::Own, "let go before the wait: neither fired nor cancelled");
    }

    #[test]
    fn each_item_on_zr_has_its_kind_and_ammunition() {
        assert_eq!(kind(0x04), (Item::Bow, Some(SEEDS)));
        for bow in [0x1e, 0x2e, 0x2f, 0x30] {
            assert_eq!(kind(bow), (Item::Bow, Some(ARROWS)));
        }
        assert_eq!((kind(0x05).0, kind(0x06).0), (Item::AimTool, Item::AimTool));
        assert_eq!((kind(0x07).0, kind(0x0a).0), (Item::Heavy, Item::Spell));
        // the boomerang, an empty slot and an unknown code: nothing
        for other in [0x03, 0xffff_ffff, 0x99] {
            assert_eq!(kind(other), (Item::None, None));
        }
    }
}
