//! Text speed and Text size: the hook site `text.letterStep` (host/oot_text_step.c, host/oot_text_size.c).
//!
//! f_80b1e140 steps a text pane's letter animation, the LetterAnimControl (x19) of the panes with "LetterAnimOn" user
//! data (dialogue, Navi, signs). The site is after it loads the pane's letter count (w9); with letters the game goes
//! on to the letters' block with the step's time in s0, which moves the letters' clock and the pauses' timer (the
//! auto-advance timer keeps the game's time). With no letters the game returns, and the site does nothing.
//!
//! - **Text speed**: the step's time times a scale (1 as shipped). A huge scale shows a page at once (one frame a
//!   pause), as the game's own skip on A does (+0x72 = 2, f_80794b00) without its flags.
//! - **Text size**: the control's pane wrapper's text scale (+0x28 and +0x38, the diagonal of its 2D scale: 0.8 each
//!   for dialogue) becomes the game's own value times the size's scale. Each field keeps the game's own value, taken
//!   again whenever the game has written it since. At Original a field never scaled is left alone, and one scaled
//!   before gets the game's value back.
//!
//! This is what the old builder's text patch did at the head of the letters' block, the same logic on the same
//! registers: the site runs right before the letter count's test, and this tests the count itself (the test reads
//! only w9, which nothing here writes).

#![allow(clippy::float_cmp, reason = "a scale of exactly 1 is the game's own, as the C tested it")]

use guest::GuestCtx;

use crate::layout::sysmods::text as layout;

/// A Text size choice.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum TextSize {
    /// The game's size.
    #[default]
    Original,
    /// 110%.
    Larger,
    /// 125%.
    Large,
    /// 150%.
    Huge,
    /// 175%.
    Largest,
}

impl TextSize {
    /// The choice of the row's number (0 Original ... 4 175%): anything out of range is Original.
    #[must_use]
    pub fn from_choice(v: i32) -> Self {
        match v {
            1 => TextSize::Larger,
            2 => TextSize::Large,
            3 => TextSize::Huge,
            4 => TextSize::Largest,
            _ => TextSize::Original,
        }
    }

    /// Its scale: 1 for Original.
    #[must_use]
    pub fn scale(self) -> f32 {
        match self {
            TextSize::Original => 1.0,
            TextSize::Larger => 1.10,
            TextSize::Large => 1.25,
            TextSize::Huge => 1.50,
            TextSize::Largest => 1.75,
        }
    }
}

/// The C's switch `HOS_TEXT_SIZE=<0..4>`, which stands over the row: `None` when it is unset or empty. A value read
/// as C's `atoi` reads it (a number at its start, else 0: Original).
#[must_use]
pub fn size_switch() -> Option<TextSize> {
    let v = host_sys::paths::switch("HOS_TEXT_SIZE")?;
    if v.is_empty() {
        return None;
    }
    Some(TextSize::from_choice(atoi(&v)))
}

/// C's `atoi`: spaces, a sign, then digits; 0 when there are none.
fn atoi(s: &str) -> i32 {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let mut n: i64 = 0;
    for b in digits.bytes().take_while(u8::is_ascii_digit) {
        n = (n * 10 + i64::from(b - b'0')).min(i64::from(i32::MAX) + 1);
    }
    let n = if neg { -n } else { n };
    i32::try_from(n).unwrap_or(if neg { i32::MIN } else { i32::MAX })
}

/// A field the size scales: its guest address, the game's own value, the value written last, and when it was last
/// stepped.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
struct Kept {
    addr: u64,
    game: u32,
    written: u32,
    seen: u32,
}

impl Kept {
    /// The value the field gets: the game's own times `s`. A field that no longer holds the value written last was
    /// written by the game since, and that is its new own value.
    fn value(&mut self, now: u32, s: f32) -> u32 {
        if now != self.written {
            self.game = now;
        }
        self.written = (f32::from_bits(self.game) * s).to_bits();
        self.written
    }
}

/// The text panes' scaled fields: what Text size remembers of them between steps (the game's own values). Only the
/// text on screen is stepped, so a new field takes the place of the one stepped longest ago, whose text is gone.
///
/// Its user keeps it behind its own lock (the steps run on the game's threads one pane at a time; the C held a spin
/// lock around the whole step).
#[derive(Debug, Clone)]
pub struct PaneSizes {
    kept: [Kept; layout::KEPT_FIELDS],
    tick: u32,
}

impl Default for PaneSizes {
    fn default() -> Self {
        Self::new()
    }
}

impl PaneSizes {
    /// No field remembered.
    #[must_use]
    pub const fn new() -> Self {
        Self { kept: [Kept { addr: 0, game: 0, written: 0, seen: 0 }; layout::KEPT_FIELDS], tick: 0 }
    }

    /// The new value of the field at `addr`, which holds `now`, at the size's scale `s`: `None` when it is to be left
    /// as it is (Original, and never scaled).
    fn step(&mut self, addr: u64, now: u32, s: f32) -> Option<u32> {
        let mut oldest = 0usize;
        let mut found = None;
        for (k, f) in self.kept.iter().enumerate() {
            if f.addr == addr {
                found = Some(k);
                break;
            }
            if f.seen < self.kept[oldest].seen {
                oldest = k;
            }
        }
        let k = match found {
            Some(k) => k,
            // (Original: a field never scaled stays the game's)
            None if s == 1.0 => return None,
            None => {
                self.kept[oldest] = Kept { addr, game: now, written: now, seen: 0 };
                oldest
            }
        };
        let f = &mut self.kept[k];
        f.seen = self.tick;
        Some(f.value(now, s))
    }

    /// Text size on a LetterAnimControl's pane (`hos_oot_text_pane`): its wrapper's two scale fields made the game's
    /// own value times `size`'s scale. Nothing for a pane not set up yet.
    pub fn scale_pane(&mut self, anim: u64, size: TextSize) {
        let s = size.scale();
        let Some(wrapper) = layout::ANIM_WRAPPER.read_ptr(anim) else { return };
        if layout::WRAPPER_PANE.read_ptr(wrapper).is_none() {
            return; // (a pane not set up yet)
        }
        self.tick = self.tick.wrapping_add(1);
        for field in [layout::WRAPPER_SCALE_X, layout::WRAPPER_SCALE_Y] {
            let Some(addr) = field.addr(wrapper) else { continue };
            let Some(now) = field.read(wrapper) else { continue };
            if let Some(v) = self.step(addr, now, s)
                && v != now
            {
                // (a write the window refuses leaves the game's: the next step tries again)
                let _ = field.write(wrapper, v);
            }
        }
    }
}

/// `text.letterStep`'s logic (`hos_text_letter_step`): with letters (w9 not 0), the step's time in s0 times
/// `speed` (Text speed's scale, 1 as shipped), and Text size on the control's pane (x19). An after site: its answer is
/// not read.
pub fn letter_step(g: &mut GuestCtx<'_>, speed: f32, size: TextSize, panes: &mut PaneSizes) {
    if g.w(layout::LETTER_COUNT_REG) == 0 {
        return; // (no letters: the game goes to its return, past the letters' block)
    }
    if speed != 1.0 {
        // (s0: the low 32 bits of v0, the rest of the register zeroed, as the lift writes s0)
        let t = g.vreg_f32(layout::STEP_VREG) * speed;
        g.set_vreg_f32(layout::STEP_VREG, t);
    }
    panes.scale_pane(g.x(layout::ANIM_REG), size);
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const ANIM: u64 = 0x9000_0000;
    const WRAPPER: u64 = 0x9000_0100;

    fn setup() {
        fake::reset();
        fake::map(ANIM, 0x400);
        fake::write_u64(ANIM + layout::ANIM_WRAPPER.offset(), WRAPPER);
        fake::write_u64(WRAPPER + layout::WRAPPER_PANE.offset(), 0x9000_0300);
        fake::write_u32(WRAPPER + layout::WRAPPER_SCALE_X.offset(), 0.8f32.to_bits());
        fake::write_u32(WRAPPER + layout::WRAPPER_SCALE_Y.offset(), 0.8f32.to_bits());
    }

    fn scale_x() -> f32 {
        let b = fake::read(WRAPPER + layout::WRAPPER_SCALE_X.offset(), 4);
        f32::from_le_bytes([b[0], b[1], b[2], b[3]])
    }

    #[test]
    fn a_choice_out_of_range_is_original() {
        assert_eq!(TextSize::from_choice(9), TextSize::Original);
        assert_eq!(TextSize::from_choice(-1).scale(), 1.0);
        assert_eq!(TextSize::from_choice(3).scale(), 1.5);
        assert_eq!(atoi(" 3x"), 3);
        assert_eq!(atoi("x"), 0);
    }

    #[test]
    fn the_size_keeps_the_games_own_value() {
        setup();
        let mut p = PaneSizes::new();
        p.scale_pane(ANIM, TextSize::Large);
        assert!((scale_x() - 1.0).abs() < 1e-6, "0.8 at 125%");
        p.scale_pane(ANIM, TextSize::Large);
        assert!((scale_x() - 1.0).abs() < 1e-6, "not scaled twice");
        fake::write_u32(WRAPPER + layout::WRAPPER_SCALE_X.offset(), 0.6f32.to_bits());
        p.scale_pane(ANIM, TextSize::Large);
        assert!((scale_x() - 0.75).abs() < 1e-6, "the game wrote its own again");
        p.scale_pane(ANIM, TextSize::Original);
        assert!((scale_x() - 0.6).abs() < 1e-6, "Original gives the game's back");
    }

    #[test]
    fn original_leaves_a_field_never_scaled() {
        setup();
        let mut p = PaneSizes::new();
        p.scale_pane(ANIM, TextSize::Original);
        assert!(fake::marks().is_empty());
    }

    #[test]
    fn no_letters_no_step() {
        setup();
        let mut raw = guest::Ctx::zeroed();
        raw.x[19] = ANIM;
        let mut g = GuestCtx::new(&mut raw);
        g.set_vreg_f32(0, 0.5);
        let mut p = PaneSizes::new();
        letter_step(&mut g, 2.0, TextSize::Original, &mut p);
        assert_eq!(g.vreg_f32(0), 0.5);
        g.set_w(9, 12);
        letter_step(&mut g, 2.0, TextSize::Original, &mut p);
        assert_eq!(g.vreg_f32(0), 1.0);
    }
}
