//! The text mod's rules (`rules.toml`, run by game-sites' rules interpreter) against its native handler
//! (`hooks::letter_step`) on the same written hits: the same step times and the same pane scales, hit after hit,
//! through every speed and size, panes written by the game between hits, and panes not set up. Game-free: the guest
//! memory is the fake game's, each side its own copy of the same panes.

use std::sync::Arc;

use game_sites::SiteId;
use game_sites::program::{Program, compile};
use game_sites::snapshot::{self, Layout};
use guest::GuestCtx;
use host_sys::fake;
use sysmod_text::hooks::{PaneSizes, TextSize, letter_step};
use sysmod_text::layout;
use sysmod_text::settings::speed_scale;

/// Native panes at `NATIVE`, the rules' at `RULES`, each `PANES` controls 0x400 apart.
const NATIVE: u64 = 0x9000_0000;
const RULES: u64 = 0x9800_0000;
const PANES: u64 = 4;

fn pane(base: u64, k: u64) -> u64 {
    base + k * 0x400
}

fn setup() {
    fake::reset();
    for base in [NATIVE, RULES] {
        for k in 0..PANES {
            let anim = pane(base, k);
            let wrapper = anim + 0x100;
            fake::map(anim, 0x400);
            fake::write_u64(anim + layout::ANIM_WRAPPER.offset(), wrapper);
            // (pane 3 is not set up: its wrapper's pane is 0)
            fake::write_u64(wrapper + layout::WRAPPER_PANE.offset(), if k == 3 { 0 } else { anim + 0x300 });
            let s = 0.8f32 - 0.1 * k as f32;
            fake::write_u32(wrapper + layout::WRAPPER_SCALE_X.offset(), s.to_bits());
            fake::write_u32(wrapper + layout::WRAPPER_SCALE_Y.offset(), (s + 0.05).to_bits());
        }
    }
}

fn scales(base: u64, k: u64) -> [u32; 2] {
    let w = pane(base, k) + 0x100;
    [layout::WRAPPER_SCALE_X.offset(), layout::WRAPPER_SCALE_Y.offset()].map(|o| {
        let b = fake::read(w + o, 4);
        u32::from_le_bytes([b[0], b[1], b[2], b[3]])
    })
}

#[test]
fn the_rules_step_and_size_the_text_as_the_native_handler_does() {
    setup();
    let rules = site_table::rules::parse(include_str!("../rules.toml")).expect("rules.toml reads");
    let layout_ = Layout::parse([("speed", "f32"), ("size", "f32")]).unwrap();
    let snap = snapshot::claim(layout_.words()).unwrap();
    let compiled = rules
        .iter()
        .map(|r| compile(sysmod_text::ID, r, &layout_, Some(snap)).map(Arc::new))
        .collect::<Result<Vec<_>, _>>()
        .expect("each rule checks against text.letterStep");
    let program = Program::new(SiteId::by_name(sysmod_text::LETTER_STEP).unwrap(), compiled).unwrap();
    let mut native = PaneSizes::new();
    let mut hits = 0;
    for speed in [0i64, 1, 2, 3, 0] {
        for size in [0i32, 2, 4, 1, 0, 3] {
            let s = speed_scale(speed);
            let z = TextSize::from_choice(size);
            snapshot::publish(snap, vec![u64::from(s.to_bits()), u64::from(z.scale().to_bits())].into_boxed_slice());
            for step in 0..12u64 {
                let k = step % PANES;
                let letters = if step % 5 == 4 { 0 } else { 1 + step as u32 };
                let time = (1.0f32 / 60.0) * (1.0 + step as f32 * 0.1);
                // (now and then the game writes a pane's scale itself, on both sides)
                if step == 7 {
                    for base in [NATIVE, RULES] {
                        let w = pane(base, 1) + 0x100;
                        fake::write_u32(w + layout::WRAPPER_SCALE_X.offset(), 0.6f32.to_bits());
                    }
                }
                let run = |base: u64, f: &mut dyn FnMut(&mut GuestCtx<'_>)| {
                    let mut raw = guest::Ctx::zeroed();
                    raw.x[layout::ANIM_REG] = pane(base, k);
                    raw.x[layout::LETTER_COUNT_REG] = u64::from(letters);
                    raw.vreg[layout::STEP_VREG] = [u64::from(time.to_bits()), 0];
                    let mut g = GuestCtx::new(&mut raw);
                    f(&mut g);
                    raw.vreg[layout::STEP_VREG]
                };
                let a = run(NATIVE, &mut |g| letter_step(g, s, z, &mut native));
                let b = run(RULES, &mut |g| {
                    program.apply(g);
                });
                assert_eq!(a, b, "the step's time (speed {speed}, size {size}, hit {step})");
                for p in 0..PANES {
                    assert_eq!(
                        scales(NATIVE, p),
                        scales(RULES, p),
                        "pane {p}'s scales (speed {speed}, size {size}, hit {step})"
                    );
                }
                hits += 1;
            }
        }
    }
    // (the mod stops: both give the game's values back)
    native.restore();
    for t in program.keep_tables() {
        t.restore();
    }
    for p in 0..PANES {
        assert_eq!(scales(NATIVE, p), scales(RULES, p), "pane {p} given back");
    }
    assert_eq!(hits, 5 * 6 * 12);
    snapshot::release(snap);
}
