//! What a hit of `text.letterStep` costs (mod-ownership.md, extension 4): the site's dispatcher with a handler that
//! does nothing, this mod's native handler, and a prototype of option A (a small handler language over the site's
//! arguments, run by an interpreter on the worker thread, no script engine). Game-free and timed: run alone, through
//! the queue (`cargo test -p sysmod-text --release --test hit_cost -- --ignored --nocapture`).
//!
//! The guest memory is the fake game's (a few mapped ranges looked through in turn), close to the real window's
//! check; the numbers compare the three ways, not the game's absolute cost.

use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use game_sites::{SiteCx, SiteId, chain};
use guest::GuestCtx;
use host_sys::fake;
use sysmod_text::hooks::PaneSizes;
use sysmod_text::layout;

const HITS: u32 = 1_000_000;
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

/// `HITS` hits of the site as the lifted hook makes them, each with letters and the step's time: ns a hit.
fn per_hit(what: &str, site: SiteId) -> f64 {
    let mut raw = host_sys::Ctx::zeroed();
    raw.x[19] = ANIM;
    raw.x[9] = 12;
    let mut run = |n: u32| {
        for _ in 0..n {
            raw.vreg[0] = [u64::from((1.0f32 / 60.0).to_bits()), 0];
            std::hint::black_box(chain::fake_hit(site, &mut raw));
        }
    };
    run(HITS / 10);
    let t = std::time::Instant::now();
    run(HITS);
    let ns = t.elapsed().as_nanos() as f64 / f64::from(HITS);
    println!("hit_cost: {what}: {ns:.1} ns a hit");
    ns
}

fn with_handler(what: &str, h: game_sites::SharedSiteFn) -> f64 {
    setup();
    let site = SiteId::by_name(sysmod_text::LETTER_STEP).expect("the mod's site");
    let on = chain::add(site, 0, game_sites::Handler::Shared(h)).unwrap();
    let ns = per_hit(what, site);
    chain::remove(on);
    ns
}

// ---- option A: a prototype of the handler language

/// One instruction over eight 64-bit registers: the site's arguments, the mod's published settings, guest reads and
/// writes by a field's offset, and the one stateful built-in Text size needs (a field scaled from the game's own value).
#[derive(Clone, Copy)]
enum Op {
    /// r = the site's argument (its register, as the site's `args` name it): x, w or s.
    ArgX(u8, u8),
    ArgW(u8, u8),
    ArgS(u8, u8),
    /// r = setting k (a float's bits, published by the mod's main thread side).
    Setting(u8, u8),
    /// Go to the instruction when r is 0.
    Jz(u8, u8),
    /// Stop.
    Ret,
    /// r = a * b, floats.
    FMul(u8, u8, u8),
    /// The argument s<n> = r.
    SetS(u8, u8),
    /// r = the u64 at base + off; 0 when it may not be read.
    Read64(u8, u8, u16),
    /// The field at base + off scaled by the factor in r from the game's own value (kept per field).
    ScaleKept(u8, u16, u8),
}

/// Text speed and Text size in the prototype language: what the builder would compile from the mod's declared
/// handler.
const PROGRAM: &[Op] = &[
    Op::ArgW(0, 9),
    Op::Jz(0, 11),
    Op::ArgS(1, 0),
    Op::Setting(2, 0),
    Op::FMul(1, 1, 2),
    Op::SetS(0, 1),
    Op::ArgX(3, 19),
    Op::Read64(4, 3, 0x28),
    Op::Jz(4, 11),
    Op::Setting(5, 1),
    Op::ScaleKept(4, 0x28, 5),
    Op::ScaleKept(4, 0x38, 5),
    Op::Ret,
];

#[derive(Clone, Copy, Default)]
struct Kept {
    addr: u64,
    game: u32,
    written: u32,
}

struct Vm {
    settings: [AtomicU32; 2],
    kept: Mutex<[Kept; layout::KEPT_FIELDS]>,
}

impl Vm {
    fn run(&self, prog: &[Op], g: &mut GuestCtx<'_>) {
        let mut r = [0u64; 8];
        let mut pc = 0usize;
        // (a bounded program: the builder checks every jump goes forward, so it ends)
        while let Some(op) = prog.get(pc) {
            pc += 1;
            match *op {
                Op::ArgX(d, n) => r[usize::from(d)] = g.x(usize::from(n)),
                Op::ArgW(d, n) => r[usize::from(d)] = u64::from(g.w(usize::from(n))),
                Op::ArgS(d, n) => r[usize::from(d)] = u64::from(g.vreg_f32(usize::from(n)).to_bits()),
                Op::Setting(d, k) => {
                    r[usize::from(d)] = u64::from(self.settings[usize::from(k)].load(Ordering::Relaxed))
                }
                Op::Jz(a, to) => {
                    if r[usize::from(a)] == 0 {
                        pc = usize::from(to);
                    }
                }
                Op::Ret => return,
                Op::FMul(d, a, b) => {
                    let f = |v: u64| f32::from_bits(v as u32);
                    r[usize::from(d)] = u64::from((f(r[usize::from(a)]) * f(r[usize::from(b)])).to_bits());
                }
                Op::SetS(n, a) => g.set_vreg_f32(usize::from(n), f32::from_bits(r[usize::from(a)] as u32)),
                Op::Read64(d, b, off) => {
                    r[usize::from(d)] = oot::mem::read::<u64>(r[usize::from(b)], u64::from(off)).unwrap_or(0);
                }
                Op::ScaleKept(b, off, s) => self.scale_kept(r[usize::from(b)], u64::from(off), r[usize::from(s)]),
            }
        }
    }

    fn scale_kept(&self, base: u64, off: u64, s: u64) {
        let Some(addr) = base.checked_add(off) else { return };
        let Some(now) = oot::mem::read::<u32>(addr, 0) else { return };
        let s = f32::from_bits(s as u32);
        let mut kept = self.kept.lock().unwrap();
        let k = match kept.iter().position(|k| k.addr == addr) {
            Some(k) => k,
            None => {
                kept[0] = Kept { addr, game: now, written: now };
                0
            }
        };
        let f = &mut kept[k];
        if now != f.written {
            f.game = now;
        }
        f.written = (f32::from_bits(f.game) * s).to_bits();
        if f.written != now {
            let _ = oot::mem::write::<u32>(addr, 0, f.written);
        }
    }
}

#[test]
#[ignore = "a timing, run on its own: cargo test -p sysmod-text --release --test hit_cost -- --ignored --nocapture"]
fn hit_cost_of_letter_step() {
    let floor = with_handler(
        "the dispatcher, a handler that only runs the rest",
        Arc::new(|cx: &mut SiteCx<'_, '_>| cx.next()),
    );
    let panes = Arc::new(Mutex::new(PaneSizes::new()));
    let native = with_handler(
        "native Rust: Text speed 2x, Text size 125%",
        Arc::new(move |cx: &mut SiteCx<'_, '_>| {
            sysmod_text::step(cx.guest(), 1, 2, &panes);
            cx.next()
        }),
    );
    let vm = Arc::new(Vm {
        settings: [AtomicU32::new(2.0f32.to_bits()), AtomicU32::new(1.25f32.to_bits())],
        kept: Mutex::new([Kept::default(); layout::KEPT_FIELDS]),
    });
    let a = with_handler(
        "option A: the prototype language, the same work",
        Arc::new(move |cx: &mut SiteCx<'_, '_>| {
            vm.run(PROGRAM, cx.guest());
            cx.next()
        }),
    );
    println!("hit_cost: over the dispatcher: native {:.1} ns, option A {:.1} ns", native - floor, a - floor);
}
