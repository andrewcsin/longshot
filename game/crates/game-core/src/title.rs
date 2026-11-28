//! The title screen's skip on the game's side: whether the title's graph has started, and the pick of a save the save
//! list's card makes (SaveCard_Pick), made for a slot. With the title graph changed (`content::ainb::title`), the game
//! then loads that save its own way. `api::title_skip` drives both, once a frame on the main thread.
//!
//! The pick: once the caption manager has loaded its six records, the one of the slot, usable and with its screenshot,
//! is the save; its slot is written into the game data's `CaptionData.SelectedSavePathIndex` through the blackboard,
//! as the card does. The records' order need not be the slots'.

use crate::call::{self, Caller};
use crate::flags::{self, GameData};
use crate::layout::title as layout;
use crate::mem;

/// What a pick came to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Pick {
    /// Not yet: the title has not started, or the save list's records are not loaded. Asked again.
    NotYet,
    /// Picked: the game loads the slot's save.
    Picked,
    /// It cannot be made (the reason, for the log).
    Cannot(&'static str),
}

/// Whether the title's graph has started (its first node set `UI_Debug_IsOpenedTitle`).
#[must_use]
pub fn opened() -> bool {
    GameData::current().and_then(|g| g.bool(flags::hash(layout::TITLE_OPENED.as_bytes()))) == Some(true)
}

/// The save list's pick of `slot`, on `c`'s guest thread with a frame below its stack.
pub fn pick(c: &mut impl Caller, slot: u32) -> Pick {
    if !opened() {
        return Pick::NotYet;
    }
    if !(layout::RECORD.exists() && layout::FIND_STRUCT.exists() && layout::SET_INT.exists()) {
        return Pick::Cannot("this game build has not the save list's functions");
    }
    let (Some(captions), Some(blackboard)) =
        (mem::read_ptr(layout::CAPTIONS_HOLDER, 0), mem::read_ptr(layout::BLACKBOARD_HOLDER, 0))
    else {
        return Pick::NotYet;
    };
    if captions == 0 || blackboard == 0 {
        return Pick::NotYet;
    }
    let Some(sp) = c.stack_pointer().and_then(|s| s.checked_sub(layout::FRAME)).map(|s| s & !0xf) else {
        return Pick::NotYet;
    };
    let out = sp + layout::FRAME_RECORD;
    let mut loaded = false;
    for i in 0..layout::RECORDS {
        if !mem::write::<u64>(out, 0, 0) {
            return Pick::NotYet;
        }
        match call::title::record(c, sp, captions, out, i) {
            Ok(true) => loaded = true,
            Ok(false) => break,
            Err(_) => return Pick::Cannot("the save list's records could not be read"),
        }
        let Some(rec) = mem::read_ptr(out, 0).filter(|&r| r != 0) else { continue };
        let usable = layout::RECORD_SLOT.read(rec) == Some(slot)
            && layout::RECORD_STATE.read(rec).is_some_and(|s| s & layout::RECORD_USABLE != 0)
            && layout::RECORD_SHOT.read(rec).is_some_and(|s| s != u64::MAX);
        if !usable {
            continue;
        }
        // (the struct's handle: 16 bytes cleared at the frame's base)
        if !mem::write_bytes(sp, 0, &[0u8; 16]) {
            return Pick::NotYet;
        }
        return match call::title::find_struct(c, sp, blackboard, sp, layout::CAPTION_DATA) {
            Ok(true) => match call::title::set_int(c, sp, blackboard, slot, sp, layout::SELECTED_SAVE) {
                Ok(()) => Pick::Picked,
                Err(_) => Pick::Cannot("the game data's int could not be set"),
            },
            Ok(false) => Pick::Cannot("the game data has no CaptionData"),
            Err(_) => Pick::Cannot("the game data's struct lookup could not be called"),
        };
    }
    if loaded { Pick::Cannot("the save list has no usable record of the slot") } else { Pick::NotYet }
}
