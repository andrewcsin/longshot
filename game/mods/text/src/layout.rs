//! The game as Text speed and size reads it: the registers `text.letterStep` hands over (`sites.toml`) and the fields
//! of the text pane it changes, in f_80b1e140, the step of a text pane's letter animation (a LetterAnimControl, the
//! panes with "LetterAnimOn" user data: dialogue, Navi, signs). Only this mod reads them, so they are the mod's, not
//! `oot::layout`'s.

use oot::mem::Field;

/// The pane's letter count (w9, the control's +0x6e): 0, no letters, and the game goes to its return.
pub const LETTER_COUNT_REG: usize = 9;
/// The LetterAnimControl (x19).
pub const ANIM_REG: usize = 19;
/// The step's time (s0), which moves the letters' clock (+0x60 += rate +0x4c * time) and the pauses' timer
/// (+0x58 -= time). The auto-advance timer (+0x5c, before) keeps the game's time.
pub const STEP_VREG: usize = 0;
/// The control's game pane wrapper.
pub const ANIM_WRAPPER: Field<u64> = Field::new(0x28);
/// The wrapper's Layout2 text box pane: 0 while the pane is not set up yet.
pub const WRAPPER_PANE: Field<u64> = Field::new(0x08);
/// The wrapper's text 2D scale across (the diagonal's first; 0.8 for dialogue), a float's bits.
pub const WRAPPER_SCALE_X: Field<u32> = Field::new(0x28);
/// ... and up.
pub const WRAPPER_SCALE_Y: Field<u32> = Field::new(0x38);
/// How many scaled fields are remembered (only the text on screen is stepped: a new one takes the place of the
/// one stepped longest ago, whose text is gone).
pub const KEPT_FIELDS: usize = 64;
