//! Graphics detail, a system mod: the detail rows the Quality preset's tiers set, each lighter or heavier than the
//! game's own at its own sites (`sites.toml`, the game's build e0f3ccfa):
//!
//! - **Level of detail** (`lod_distance`): the scene's model LOD start coefficient, docked and handheld, times the
//!   choice's factor (`lod.modelStartCoefDocked`, `lod.modelStartCoefHandheld`).
//! - **Tree and bush distance** (`foliage_distance`): the foliage view's six tree distances where its paths join
//!   (`foliage.lodDistances`), and its undergrowth's two (`foliage.undergrowthDistances`, the factor 0.25 or more).
//! - **Ambient occlusion** (`ambient_occlusion`): Off skips the SSAO pass (`ssao.enable`, from the second frame after
//!   the start: the frame's end binds the white texture every frame, the first's not checked); the others scale the SAO
//!   path's sample count (`ssao.saoSamples`), kept 1 to 16 (the game's table).
//! - **Bloom** (`bloom_quality`): Off returns from its draw (`bloom.enable`); Low and Medium shrink it
//!   (`bloom.resolutionScale`), Low without its extra blur passes (`bloom.exIteration`).
//! - **Depth of field** (`depth_of_field`): Off returns from its draw (`dof.enable`); Low and High set the lens DoF's
//!   quality, 0 and 2 (`dof.cocQualityNear`, `dof.cocQualityFar`), never 3 or more.
//! - **Water reflections** (`water_reflections`): the planar reflection's size (`reflection.planarScaleX`, `...Y`), Low
//!   without its blur passes (`reflection.planarBlurNum` and its loop's re-read, `...Loop`, the same value).
//! - **Reflection updates** (`reflection_probes`): the cube map scheduler's faces per unit (`cubemap.faceBudget`):
//!   every 4th, 3rd or 2nd frame alone (none on the others; the burst after a camera jump at most 2 or 3 faces on the
//!   first two), or 2 or 3 faces a frame where the game asks 1 (the frame's budget then 6 or less, never raised).
//! - **Volumetric fog** (`volumetric_fog`): this frame's resolution scale (`volumeFog.resScale`), each of its three
//!   floats at most the choice's (0.5, 0.75), never above the game's own (its volumes are allocated at init).
//! - **Particles** (`particle_density`): both emission paths' counts times the choice's factor (`vfx.emissionScale`,
//!   `vfx.distanceEmissionScale`) and each effect limiter group's cap lowered (`vfx.limiterEmitLimit`), never raised,
//!   never below 1.
//!
//! Each row's Game's (its default, Switch 2 (Default)'s) writes nothing. The main thread stores each row's choice in an
//! atomic at the start and at each change; a handler reads its row's with one load. A site is handled only while its
//! row's choice changes something there ([`Use::wants`]), so at Game's the site is dormant (its flag off). The sites are
//! the mod's own, not outcome sites: the handlers need `hooks.unsafe`, and the journal takes them off when the mod
//! stops; nothing is left written (registers, and the fog's scale the game stores again each frame).
//!
//! Each site says the first value it changes in the log, once a run and again after its row's change (`detail:
//! vfx.limiterEmitLimit: 12 -> 6`, `detail: ssao.enable: off`), from the next frame: proof that its handler ran.

pub mod layout;

use std::collections::VecDeque;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU8, AtomicU32, Ordering};
use std::sync::{Mutex, MutexGuard, PoisonError};

use api::error::ApiResult;
use api::mods::{Mod, ModCx, ModError};
use api::services::native::SiteHandler;
use api::settings::SettingValue;
use game_sites::SiteCx;
use guest::GuestCtx;

/// The mod's id.
pub const ID: &str = "system/detail";

/// A row of the mod's, in its manifest's order.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Row {
    /// Level of detail.
    Lod,
    /// Tree and bush distance.
    Foliage,
    /// Ambient occlusion.
    Ao,
    /// Bloom.
    Bloom,
    /// Depth of field.
    Dof,
    /// Water reflections.
    Reflections,
    /// Reflection updates.
    Probes,
    /// Volumetric fog.
    Fog,
    /// Particles.
    Particles,
}

impl Row {
    /// Every row, in the manifest's order.
    pub const ALL: [Row; 9] = [
        Row::Lod,
        Row::Foliage,
        Row::Ao,
        Row::Bloom,
        Row::Dof,
        Row::Reflections,
        Row::Probes,
        Row::Fog,
        Row::Particles,
    ];

    /// Its setting's key.
    #[must_use]
    pub const fn key(self) -> &'static str {
        KEYS[self as usize]
    }

    /// Its Game's choice, the default.
    #[must_use]
    pub const fn game(self) -> u8 {
        GAMES[self as usize]
    }

    /// How many choices it has.
    #[must_use]
    pub const fn choices(self) -> u8 {
        CHOICES[self as usize]
    }

    /// The row of a setting's key.
    #[must_use]
    pub fn of_key(key: &str) -> Option<Row> {
        Row::ALL.into_iter().find(|r| r.key() == key)
    }
}

/// The rows' keys, in [`Row::ALL`]'s order.
pub const KEYS: [&str; 9] = [
    "lod_distance",
    "foliage_distance",
    "ambient_occlusion",
    "bloom_quality",
    "depth_of_field",
    "water_reflections",
    "reflection_probes",
    "volumetric_fog",
    "particle_density",
];
/// Each row's Game's choice (its default).
pub const GAMES: [u8; 9] = [2, 2, 3, 3, 2, 2, 3, 2, 3];
/// How many choices each row has.
pub const CHOICES: [u8; 9] = [6, 5, 6, 4, 4, 3, 6, 3, 4];

/// Level of detail's factors: 75 %, 88 %, Game's, 125 %, 150 %, 200 %.
pub const LOD_FACTORS: [f32; 6] = [0.75, 0.88, 1.0, 1.25, 1.5, 2.0];
/// Tree and bush distance's factors: 60 %, 75 %, Game's, 125 %, 150 %.
pub const FOLIAGE_FACTORS: [f32; 5] = [0.6, 0.75, 1.0, 1.25, 1.5];
/// The undergrowth's least factor: a reader divides by near^2 - far^2.
pub const UNDERGROWTH_MIN_FACTOR: f32 = 0.25;

/// Ambient occlusion's choices.
pub const AO_OFF: u8 = 0;
/// Half the game's samples.
pub const AO_LOW: u8 = 1;
/// Three quarters of them.
pub const AO_MEDIUM: u8 = 2;
/// One and a half times them.
pub const AO_HIGH: u8 = 4;
/// The most the table holds.
pub const AO_HIGHEST: u8 = 5;
/// The fewest samples Low and Medium lower to (a game's count below it is kept).
pub const SAO_LOWERED_MIN: u32 = 2;
/// The frames since the start before Off skips the pass (the frame's end binds the white texture as the AO from then on).
pub const AO_OFF_FROM_FRAME: u32 = 2;

/// Bloom's choices: Off, Low, Medium (Game's the last).
pub const BLOOM_OFF: u8 = 0;
/// Half the size, no extra blur passes.
pub const BLOOM_LOW: u8 = 1;
/// Bloom's size factors, by choice (Off and Game's none).
pub const BLOOM_SCALES: [f32; 4] = [1.0, 0.5, 0.75, 1.0];

/// Depth of field's choices: Off, Low, Game's, High.
pub const DOF_OFF: u8 = 0;
/// The fewest taps.
pub const DOF_LOW: u8 = 1;
/// The most taps.
pub const DOF_HIGH: u8 = 3;

/// Water reflections' Low: half the size, no blur passes.
pub const REFLECTIONS_LOW: u8 = 0;
/// Water reflections' size factors, by choice: Low, Medium, Game's.
pub const REFLECTION_SCALES: [f32; 3] = [0.5, 0.75, 1.0];

/// Reflection updates' first choices, Every 4th, 3rd and 2nd frame: the frame stride, and the most faces a unit gets
/// at once (the game's burst after a camera jump is 7; `u32::MAX` keeps it).
pub const PROBE_STRIDES: [(u32, u32); 3] = [(4, 2), (3, 3), (2, u32::MAX)];
/// Reflection updates' last choices, 2 and 3 faces a frame: the faces a unit gets where the game asks 1.
pub const PROBE_FACES: [u32; 2] = [2, 3];

/// Volumetric fog's caps on each of its scale's floats, by choice: Low, Medium (Game's none). 0.5 is the game's own
/// Handheld scale; lower is not known to work.
pub const FOG_CAPS: [f32; 2] = [0.5, 0.75];

/// Particles' emission factors, by choice: 25 %, 40 %, 60 % (Game's none).
pub const EMISSION_FACTORS: [f32; 3] = [0.25, 0.4, 0.6];
/// Particles' limiter factors on the effects at once, by choice (lowered only).
pub const LIMITER_FACTORS: [f64; 3] = [0.5, 0.6, 0.75];

/// The undergrowth's factor for a tree factor.
#[must_use]
pub fn undergrowth_factor(f: f32) -> f32 {
    f.max(UNDERGROWTH_MIN_FACTOR)
}

/// `n * f`, rounded to the nearest whole count (saturating).
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn rounded(n: u32, f: f64) -> u32 {
    // (n * f is finite and at least 0: a float to int cast saturates at u32::MAX)
    (f64::from(n) * f).round() as u32
}

/// The SAO path's sample count for an Ambient occlusion choice and the game's count, `None` for the game's (Off and
/// Game's): Low and Medium lower it (to 2 or more, never above the game's), High raises it, Highest is 16; each 1 to 16.
#[must_use]
pub fn sao_samples(choice: u8, game: u32) -> Option<u32> {
    let lowered = |f| rounded(game, f).max(SAO_LOWERED_MIN).min(game);
    let n = match choice {
        AO_LOW => lowered(0.5),
        AO_MEDIUM => lowered(0.75),
        AO_HIGH => rounded(game, 1.5),
        AO_HIGHEST => *layout::SAO_SAMPLES.end(),
        _ => return None,
    };
    Some(n.clamp(*layout::SAO_SAMPLES.start(), *layout::SAO_SAMPLES.end()))
}

/// An effect limiter group's cap lowered by `f`: `max(1, min(limit, ceil(limit * f)))`, never above the game's (0 stays
/// 0).
#[must_use]
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
pub fn limited(limit: u32, f: f64) -> u32 {
    // (limit * f is finite and at least 0: the cast saturates)
    let n = (f64::from(limit) * f).ceil() as u32;
    n.max(1).min(limit)
}

/// The cube map scheduler's faces-per-unit cap and frame budget for a Reflection updates choice on the mod's frame
/// `frame`, from the game's `(cap, budget)`. Every 4th, 3rd and 2nd frame: no face on the other frames, the burst at
/// most 2 or 3 faces on the first two; 2 and 3 faces a frame: that many where the game asks 1, its burst kept. The
/// budget is never raised, and is 6 or less wherever the cap is raised past 1 or a burst is cut (Game's: as it is).
#[must_use]
pub fn probe_faces(choice: u8, frame: u32, cap: u32, budget: u32) -> (u32, u32) {
    let i = usize::from(choice);
    let new = if let Some(&(stride, burst)) = PROBE_STRIDES.get(i) {
        if frame.is_multiple_of(stride) { cap.min(burst) } else { 0 }
    } else if let Some(&k) = i.checked_sub(PROBE_STRIDES.len() + 1).and_then(|i| PROBE_FACES.get(i))
        && cap == 1
    {
        k
    } else {
        cap
    };
    let budget = if new != cap && new > 1 { budget.min(layout::PROBE_BUDGET_MAX) } else { budget };
    (new, budget)
}

/// The lines kept for the log between two frames (each site says its first change once; the rest are dropped).
pub const NOTES_KEPT: usize = 32;

/// What a handler changed at its hit, for the log's line (made only the first time a site changes something).
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Change {
    /// A pass skipped: its enable written 0.
    Off,
    /// A count, from the game's to the written one.
    Count(i64, i64),
    /// A float (the first of the site's), from the game's to the written one.
    Scale(f32, f32),
}

impl Change {
    /// The change as the log says it.
    #[must_use]
    pub fn text(self) -> String {
        match self {
            Change::Off => "off".to_owned(),
            Change::Count(a, b) => format!("{a} -> {b}"),
            Change::Scale(a, b) => format!("{a:?} -> {b:?}"),
        }
    }
}

fn scale(g: &mut GuestCtx<'_>, vreg: usize, f: f32) -> Option<Change> {
    let old = g.vreg_f32(vreg);
    let new = old * f;
    g.set_vreg_f32(vreg, new);
    (new != old).then_some(Change::Scale(old, new))
}

fn set_count(g: &mut GuestCtx<'_>, reg: usize, new: u32) -> Option<Change> {
    let old = g.w(reg);
    (new != old).then(|| {
        g.set_w(reg, new);
        Change::Count(i64::from(old), i64::from(new))
    })
}

fn lower_count(g: &mut GuestCtx<'_>, reg: usize) -> Option<Change> {
    let old = g.w(reg).cast_signed();
    (old > 0).then(|| {
        g.set_w(reg, 0);
        Change::Count(i64::from(old), 0)
    })
}

fn switch_off(g: &mut GuestCtx<'_>, reg: usize) -> Option<Change> {
    (g.w(reg) != 0).then(|| {
        g.set_w(reg, 0);
        Change::Off
    })
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

/// What the handlers share with the main thread: each row's choice, the frames since the start, whether each site has
/// said its first change, and the lines to log.
#[derive(Debug)]
pub struct Shared {
    choices: [AtomicU8; Row::ALL.len()],
    frames: AtomicU32,
    told: [AtomicBool; USES.len()],
    notes: Mutex<VecDeque<String>>,
}

impl Shared {
    /// Every row at Game's, no frame yet, nothing said.
    #[must_use]
    pub fn new() -> Self {
        Self {
            choices: GAMES.map(AtomicU8::new),
            frames: AtomicU32::new(0),
            told: std::array::from_fn(|_| AtomicBool::new(false)),
            notes: Mutex::new(VecDeque::new()),
        }
    }

    /// The row's choice from now on: a setting's value, Game's for one that is no choice of the row's. Its sites say
    /// their first change again.
    pub fn set(&self, row: Row, value: i64) {
        let c = u8::try_from(value).ok().filter(|&c| c < row.choices()).unwrap_or(row.game());
        self.choices[row as usize].store(c, Ordering::Relaxed);
        for (u, told) in USES.iter().zip(&self.told) {
            if u.row == row {
                told.store(false, Ordering::Relaxed);
            }
        }
    }

    /// The row's choice now.
    #[must_use]
    pub fn choice(&self, row: Row) -> u8 {
        self.choices[row as usize].load(Ordering::Relaxed)
    }

    /// A frame passed (the main thread's, at each acquire phase).
    pub fn frame(&self) {
        let n = self.frames.load(Ordering::Relaxed);
        self.frames.store(n.saturating_add(1), Ordering::Relaxed);
    }

    /// [`USES`]' site `i` hit: its handler run, and its first change since the start or its row's last change noted
    /// for the log (`detail: <site>: <change>`).
    pub fn hit(&self, i: usize, g: &mut GuestCtx<'_>) {
        let Some(u) = USES.get(i) else { return };
        if let Some(change) = (u.run)(self, g)
            && !self.told[i].load(Ordering::Relaxed)
            && !self.told[i].swap(true, Ordering::Relaxed)
        {
            let mut q = lock(&self.notes);
            if q.len() < NOTES_KEPT {
                q.push_back(format!("detail: {}: {}", u.site, change.text()));
            }
        }
    }

    /// The lines to log since the last call.
    pub fn take_notes(&self) -> Vec<String> {
        lock(&self.notes).drain(..).collect()
    }

    /// `lod.modelStartCoef*`: the coefficient times Level of detail's factor.
    pub fn lod_coef(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let c = self.choice(Row::Lod);
        let &f = LOD_FACTORS.get(usize::from(c)).filter(|_| c != Row::Lod.game())?;
        scale(g, layout::LOD_COEF_VREG, f)
    }

    fn foliage_factor(&self) -> Option<f32> {
        let c = self.choice(Row::Foliage);
        FOLIAGE_FACTORS.get(usize::from(c)).copied().filter(|_| c != Row::Foliage.game())
    }

    /// `foliage.lodDistances`: the six tree distances times Tree and bush distance's factor (the ornament's said).
    pub fn foliage_distances(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let f = self.foliage_factor()?;
        let [first, rest @ ..] = layout::FOLIAGE_VREGS;
        let change = scale(g, first, f);
        for r in rest {
            scale(g, r, f);
        }
        change
    }

    /// `foliage.undergrowthDistances`: the undergrowth's two distances times the factor, 0.25 or more (the near's
    /// said).
    pub fn undergrowth_distances(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let f = undergrowth_factor(self.foliage_factor()?);
        let [near, far] = layout::UNDERGROWTH_VREGS;
        let change = scale(g, near, f);
        scale(g, far, f);
        change
    }

    /// `ssao.enable`: Off from the second frame after the start.
    pub fn ssao_enable(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        if self.choice(Row::Ao) == AO_OFF && self.frames.load(Ordering::Relaxed) >= AO_OFF_FROM_FRAME {
            switch_off(g, layout::SSAO_ENABLE_REG)
        } else {
            None
        }
    }

    /// `ssao.saoSamples`: the SAO path's sample count ([`sao_samples`]).
    pub fn sao_samples(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let n = sao_samples(self.choice(Row::Ao), g.w(layout::SAO_SAMPLES_REG))?;
        set_count(g, layout::SAO_SAMPLES_REG, n)
    }

    /// `bloom.enable`: Off.
    pub fn bloom_enable(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        (self.choice(Row::Bloom) == BLOOM_OFF).then(|| switch_off(g, layout::BLOOM_ENABLE_REG))?
    }

    /// `bloom.resolutionScale`: the size times Low's or Medium's factor.
    pub fn bloom_scale(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let c = self.choice(Row::Bloom);
        let &f = BLOOM_SCALES.get(usize::from(c)).filter(|_| c != BLOOM_OFF && c != Row::Bloom.game())?;
        scale(g, layout::BLOOM_SCALE_VREG, f)
    }

    /// `bloom.exIteration`: Low's no extra blur passes (a count of 0 or less kept).
    pub fn bloom_ex(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        (self.choice(Row::Bloom) == BLOOM_LOW).then(|| lower_count(g, layout::BLOOM_EX_REG))?
    }

    /// `dof.enable`: Off.
    pub fn dof_enable(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        (self.choice(Row::Dof) == DOF_OFF).then(|| switch_off(g, layout::DOF_ENABLE_REG))?
    }

    /// `dof.cocQuality*`: Low's quality 0, High's 2.
    pub fn dof_quality(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let q = match self.choice(Row::Dof) {
            DOF_LOW => 0,
            DOF_HIGH => layout::DOF_QUALITY_MAX,
            _ => return None,
        };
        set_count(g, layout::DOF_QUALITY_REG, q)
    }

    fn reflection_scale(&self, g: &mut GuestCtx<'_>, vreg: usize) -> Option<Change> {
        let c = self.choice(Row::Reflections);
        let &f = REFLECTION_SCALES.get(usize::from(c)).filter(|_| c != Row::Reflections.game())?;
        scale(g, vreg, f)
    }

    /// `reflection.planarScaleX`: the width times the factor.
    pub fn reflection_x(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        self.reflection_scale(g, layout::REFLECTION_X_VREG)
    }

    /// `reflection.planarScaleY`: the height times the factor.
    pub fn reflection_y(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        self.reflection_scale(g, layout::REFLECTION_Y_VREG)
    }

    /// `reflection.planarBlurNum*`: Low's no blur passes, at both reads (a count of 0 or less kept).
    pub fn reflection_blur(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        (self.choice(Row::Reflections) == REFLECTIONS_LOW).then(|| lower_count(g, layout::REFLECTION_BLUR_REG))?
    }

    /// `cubemap.faceBudget`: the unit's faces this frame ([`probe_faces`]).
    pub fn probe_faces(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let c = self.choice(Row::Probes);
        if c == Row::Probes.game() {
            return None;
        }
        let budget = g.w(layout::PROBE_BUDGET_REG);
        let (cap, new_budget) = probe_faces(c, self.frames.load(Ordering::Relaxed), g.w(layout::PROBE_CAP_REG), budget);
        if new_budget != budget {
            g.set_w(layout::PROBE_BUDGET_REG, new_budget);
        }
        set_count(g, layout::PROBE_CAP_REG, cap)
    }

    /// `volumeFog.resScale`: each float of this frame's scale at most the choice's cap, never above the game's (the
    /// first one lowered said).
    pub fn fog_scale(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let &cap = FOG_CAPS.get(usize::from(self.choice(Row::Fog)))?;
        let fog = g.x(layout::FOG_REG);
        if fog == 0 {
            return None;
        }
        let mut change = None;
        for field in layout::FOG_SCALE {
            // (memory the game just wrote; a refusal leaves the game's)
            if let Some(v) = field.read(fog).filter(|&v| v > cap)
                && field.write(fog, cap)
            {
                change = change.or(Some(Change::Scale(v, cap)));
            }
        }
        change
    }

    fn emission_factor(&self) -> Option<f32> {
        EMISSION_FACTORS.get(usize::from(self.choice(Row::Particles))).copied()
    }

    /// `vfx.emissionScale`: a time-based emitter's rate scale times the factor.
    pub fn emission(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        scale(g, layout::EMISSION_VREG, self.emission_factor()?)
    }

    /// `vfx.distanceEmissionScale`: a distance-based emitter's emissions this frame times the factor.
    pub fn distance_emission(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        scale(g, layout::DISTANCE_EMISSION_VREG, self.emission_factor()?)
    }

    /// `vfx.limiterEmitLimit`: the group's cap lowered ([`limited`]).
    pub fn limiter(&self, g: &mut GuestCtx<'_>) -> Option<Change> {
        let &f = LIMITER_FACTORS.get(usize::from(self.choice(Row::Particles)))?;
        set_count(g, layout::LIMITER_REG, limited(g.w(layout::LIMITER_REG), f))
    }
}

impl Default for Shared {
    fn default() -> Self {
        Self::new()
    }
}

/// A site's handler: what it changed, `None` when nothing.
pub type Handler = fn(&Shared, &mut GuestCtx<'_>) -> Option<Change>;

/// A site the mod handles: its row, the choices that change something there, and its handler.
#[derive(Debug, Clone, Copy)]
pub struct Use {
    /// The site's name.
    pub site: &'static str,
    /// The row it serves.
    pub row: Row,
    /// Whether a choice of the row's changes something at the site (the handler is on only then).
    pub wants: fn(u8) -> bool,
    /// The handler.
    pub run: Handler,
}

const fn not_game_lod(c: u8) -> bool {
    c != Row::Lod.game()
}
const fn not_game_foliage(c: u8) -> bool {
    c != Row::Foliage.game()
}
const fn ao_off(c: u8) -> bool {
    c == AO_OFF
}
const fn ao_samples(c: u8) -> bool {
    c != AO_OFF && c != Row::Ao.game()
}
const fn bloom_off(c: u8) -> bool {
    c == BLOOM_OFF
}
const fn bloom_smaller(c: u8) -> bool {
    c != BLOOM_OFF && c != Row::Bloom.game()
}
const fn bloom_low(c: u8) -> bool {
    c == BLOOM_LOW
}
const fn dof_off(c: u8) -> bool {
    c == DOF_OFF
}
const fn dof_quality(c: u8) -> bool {
    c == DOF_LOW || c == DOF_HIGH
}
const fn not_game_reflections(c: u8) -> bool {
    c != Row::Reflections.game()
}
const fn reflections_low(c: u8) -> bool {
    c == REFLECTIONS_LOW
}
const fn not_game_probes(c: u8) -> bool {
    c != Row::Probes.game()
}
const fn not_game_fog(c: u8) -> bool {
    c != Row::Fog.game()
}
const fn not_game_particles(c: u8) -> bool {
    c != Row::Particles.game()
}

/// The sites the mod handles, in its manifest's order.
pub const USES: [Use; 21] = [
    Use { site: "lod.modelStartCoefDocked", row: Row::Lod, wants: not_game_lod, run: Shared::lod_coef },
    Use { site: "lod.modelStartCoefHandheld", row: Row::Lod, wants: not_game_lod, run: Shared::lod_coef },
    Use { site: "foliage.lodDistances", row: Row::Foliage, wants: not_game_foliage, run: Shared::foliage_distances },
    Use {
        site: "foliage.undergrowthDistances",
        row: Row::Foliage,
        wants: not_game_foliage,
        run: Shared::undergrowth_distances,
    },
    Use { site: "ssao.enable", row: Row::Ao, wants: ao_off, run: Shared::ssao_enable },
    Use { site: "ssao.saoSamples", row: Row::Ao, wants: ao_samples, run: Shared::sao_samples },
    Use { site: "bloom.enable", row: Row::Bloom, wants: bloom_off, run: Shared::bloom_enable },
    Use { site: "bloom.resolutionScale", row: Row::Bloom, wants: bloom_smaller, run: Shared::bloom_scale },
    Use { site: "bloom.exIteration", row: Row::Bloom, wants: bloom_low, run: Shared::bloom_ex },
    Use { site: "dof.enable", row: Row::Dof, wants: dof_off, run: Shared::dof_enable },
    Use { site: "dof.cocQualityNear", row: Row::Dof, wants: dof_quality, run: Shared::dof_quality },
    Use { site: "dof.cocQualityFar", row: Row::Dof, wants: dof_quality, run: Shared::dof_quality },
    Use {
        site: "reflection.planarScaleX",
        row: Row::Reflections,
        wants: not_game_reflections,
        run: Shared::reflection_x,
    },
    Use {
        site: "reflection.planarScaleY",
        row: Row::Reflections,
        wants: not_game_reflections,
        run: Shared::reflection_y,
    },
    Use {
        site: "reflection.planarBlurNum",
        row: Row::Reflections,
        wants: reflections_low,
        run: Shared::reflection_blur,
    },
    Use {
        site: "reflection.planarBlurNumLoop",
        row: Row::Reflections,
        wants: reflections_low,
        run: Shared::reflection_blur,
    },
    Use { site: "cubemap.faceBudget", row: Row::Probes, wants: not_game_probes, run: Shared::probe_faces },
    Use { site: "volumeFog.resScale", row: Row::Fog, wants: not_game_fog, run: Shared::fog_scale },
    Use { site: "vfx.emissionScale", row: Row::Particles, wants: not_game_particles, run: Shared::emission },
    Use {
        site: "vfx.distanceEmissionScale",
        row: Row::Particles,
        wants: not_game_particles,
        run: Shared::distance_emission,
    },
    Use { site: "vfx.limiterEmitLimit", row: Row::Particles, wants: not_game_particles, run: Shared::limiter },
];

/// Graphics detail.
#[derive(Debug)]
pub struct Detail {
    shared: Arc<Shared>,
    /// Each of [`USES`]' handlers while it is on.
    on: [Option<SiteHandler>; USES.len()],
}

impl Detail {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { shared: Arc::new(Shared::new()), on: std::array::from_fn(|_| None) }
    }

    fn read(&self, cx: &mut ModCx<'_>, row: Row) -> ApiResult<()> {
        let v = match cx.settings().get(row.key())? {
            SettingValue::Int(i) => i,
            _ => i64::from(row.game()),
        };
        self.shared.set(row, v);
        Ok(())
    }

    /// Each site's handler on while its row's choice wants it, off otherwise.
    fn sync(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        for (i, (u, on)) in USES.iter().zip(self.on.iter_mut()).enumerate() {
            let want = (u.wants)(self.shared.choice(u.row));
            match on.take() {
                Some(h) if !want => cx.api.site_handler_remove(h),
                Some(h) => *on = Some(h),
                None if want => {
                    let shared = Arc::clone(&self.shared);
                    let f = move |scx: &mut SiteCx<'_, '_>| -> i32 {
                        let answer = scx.next();
                        shared.hit(i, scx.guest());
                        answer
                    };
                    *on = Some(cx.api.site_handler(u.site, 0, Arc::new(f))?);
                }
                None => {}
            }
        }
        Ok(())
    }
}

impl Default for Detail {
    fn default() -> Self {
        Self::new()
    }
}

impl Mod for Detail {
    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        cx.api.require(api::bindings::Permission::HooksUnsafe)?;
        // (an earlier run's handlers were taken off by the journal; its frames counted another start)
        self.shared = Arc::new(Shared::new());
        self.on = std::array::from_fn(|_| None);
        for row in Row::ALL {
            self.read(cx, row)?;
        }
        self.sync(cx)
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        self.shared.frame();
        for line in self.shared.take_notes() {
            cx.api.log(api::services::LogLevel::Info, &line);
        }
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        let Some(row) = Row::of_key(key) else { return };
        // (a setting that cannot be read keeps the choice before)
        if self.read(cx, row).is_ok()
            && let Err(e) = self.sync(cx)
        {
            cx.api.log(api::services::LogLevel::Warn, &format!("detail: {key}: {e}"));
        }
    }
}

api::native_mod!(Detail::new(), keys: [
    "lod_distance",
    "foliage_distance",
    "ambient_occlusion",
    "bloom_quality",
    "depth_of_field",
    "water_reflections",
    "reflection_probes",
    "volumetric_fog",
    "particle_density",
]);

#[cfg(test)]
mod tests;
