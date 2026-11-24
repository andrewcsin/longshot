//! The Debug tab's Inventory page and Switch age row, told what the game side read (`game/oot_cheat_items.h`): each
//! item's count as `rx_option_set(OOT_CHEAT_ITEM_BASE + i, count)` and Link's age as `OOT_CHEAT_AGE_ID`, as the C's
//! `oot_inventory_refresh` did. Only a value that changed is sent again; -1 is "not known" (no save loaded).

use std::sync::Mutex;

/// `OOT_CHEAT_ITEM_BASE`: the first item's option id.
pub const ITEM_BASE: i32 = 4096;
/// `OOT_CHEAT_AGE_ID`: Link's age (0 the child, 1 the adult, -1 not known).
pub const AGE_ID: i32 = 4090;

static SENT: Mutex<Option<(Vec<i32>, i32)>> = Mutex::new(None);

/// The values the menu gets for an inventory read: each item's count (-1 not known), and the age's.
#[must_use]
pub fn values(inv: &oot::travel::Inventory) -> (Vec<i32>, i32) {
    let counts = inv.counts.iter().map(|c| c.unwrap_or(-1)).collect();
    let age = match inv.age {
        Some(oot::travel::Age::Child) => 0,
        Some(oot::travel::Age::Adult) => 1,
        None => -1,
    };
    (counts, age)
}

/// The changes since the last call, as (option id, value) pairs.
#[must_use]
pub fn changes(before: Option<&(Vec<i32>, i32)>, now: &(Vec<i32>, i32)) -> Vec<(i32, i32)> {
    let mut out = Vec::new();
    for (i, &c) in now.0.iter().enumerate() {
        if before.and_then(|b| b.0.get(i)) != Some(&c) {
            out.push((ITEM_BASE + i32::try_from(i).unwrap_or(i32::MAX - ITEM_BASE), c));
        }
    }
    if before.map(|b| b.1) != Some(now.1) {
        out.push((AGE_ID, now.1));
    }
    out
}

/// Sends the menu what changed since the last frame (the acquire step).
pub fn publish() {
    let now = values(&oot::travel::inventory());
    let mut sent = SENT.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    for (id, v) in changes(sent.as_ref(), &now) {
        host_sys::options::set_renderer(id, v);
    }
    *sent = Some(now);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_what_changed_is_sent() {
        let a = (vec![1, -1, 3], -1);
        assert_eq!(changes(None, &a), vec![(4096, 1), (4097, -1), (4098, 3), (4090, -1)]);
        let b = (vec![1, 2, 3], 1);
        assert_eq!(changes(Some(&a), &b), vec![(4097, 2), (4090, 1)]);
        assert!(changes(Some(&b), &b).is_empty());
    }
}
