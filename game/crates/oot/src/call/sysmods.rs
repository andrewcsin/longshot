//! Calls into the game for the system mods: the pause menu background's pieces (Widescreen's Ultrawide menus at
//! Extended), and a replace site's own function (Voice language's `options.voiceWritten`).

use guest::{CallOpts, GameFn};

use super::{Caller, GameCallError, fixed};
use crate::layout::sysmods::wide as layout;

/// f_8154f1c0(record, a, b): packs the picture's record at `record` into the frame's constants, which it writes at
/// `out` (its x8: three words). `a` and `b` are what the picture draws with's +0x18 and +0x20.
///
/// On the game's thread that draws (a site's context): the record is on that thread's stack.
pub fn pack_picture(caller: &mut impl Caller, record: u64, a: u64, b: u64, out: u64) -> Result<(), GameCallError> {
    let f = fixed(layout::BG_PACK, "the picture record's pack (f_8154f1c0)")?;
    caller.call_with(f, CallOpts { x8: Some(out), ..CallOpts::default() }, &[record, a, b])?;
    Ok(())
}

/// f_81550720(drawer, with): draws the drawer with the constants it keeps (at its +0x48).
pub fn draw_picture(caller: &mut impl Caller, drawer: u64, with: u64) -> Result<(), GameCallError> {
    let f = fixed(layout::BG_DRAW, "the picture's draw (f_81550720)")?;
    caller.call(f, &[drawer, with])?;
    Ok(())
}

/// Whether this build has the picture's draw (the pieces are drawn only then).
#[must_use]
pub fn has_draw_picture() -> bool {
    layout::BG_DRAW.exists()
}

/// A replace site's own function (`callee`, the `hos_site_callee` its hook stored) called with the site's arguments
/// and its link register as the game's caller had it: its x0.
pub fn callee(caller: &mut impl Caller, callee: u64, args: &[u64], lr: u64) -> Result<u64, GameCallError> {
    let f = fixed(GameFn(callee), "the site's own function")?;
    Ok(caller.call_with(f, CallOpts { lr: Some(lr), ..CallOpts::default() }, args)?.x0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn a_draw_this_build_lacks_is_not_made() {
        fake::reset();
        let mut own = crate::call::OwnThread;
        assert!(!has_draw_picture());
        assert!(matches!(draw_picture(&mut own, 1, 2), Err(GameCallError::NotInBuild(_))));
        assert!(matches!(callee(&mut own, 0x8100_0000, &[], 0), Err(GameCallError::NotInBuild(_))));
    }
}
