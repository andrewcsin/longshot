use std::sync::Arc;

use api::ModId;
use api::disk::MemDisk;
use api::perms::Grants;
use api::services::Services;
use api::settings::{SettingKind, Store};
use game_sites::{MainThread, SiteId};
use host_sys::fake;

use super::*;

/// A context with every register a distinct value (x0..x30 and s0..s31 alike).
fn regs() -> guest::Ctx {
    let mut raw = guest::Ctx::zeroed();
    for (i, x) in raw.x.iter_mut().enumerate().take(31) {
        *x = 0x10 + i as u64;
    }
    for (i, v) in raw.vreg.iter_mut().enumerate() {
        *v = [u64::from((1.5 + i as f32).to_bits()), 0];
    }
    raw
}

/// Each of [`USES`]' sites hit once on `raw`.
fn run_all(s: &Shared, raw: &mut guest::Ctx) {
    let mut g = GuestCtx::new(raw);
    for i in 0..USES.len() {
        s.hit(i, &mut g);
    }
}

fn one(s: &Shared, raw: &mut guest::Ctx, run: Handler) -> Option<Change> {
    run(s, &mut GuestCtx::new(raw))
}

fn site(name: &str) -> usize {
    USES.iter().position(|u| u.site == name).expect("a site of the mod's")
}

#[test]
fn each_site_says_its_first_change_once_and_again_after_its_rows_change() {
    let s = with(Row::Particles, 1);
    s.set(Row::Ao, i64::from(AO_OFF));
    s.frame();
    s.frame();
    let limiter = site("vfx.limiterEmitLimit");
    let mut raw = regs();
    for _ in 0..3 {
        raw.x[layout::LIMITER_REG] = 12;
        s.hit(limiter, &mut GuestCtx::new(&mut raw));
        assert_eq!(raw.x[layout::LIMITER_REG], 8, "lowered at every hit");
    }
    raw.x[layout::SSAO_ENABLE_REG] = 1;
    s.hit(site("ssao.enable"), &mut GuestCtx::new(&mut raw));
    raw.x[layout::LIMITER_REG] = 1;
    s.hit(limiter, &mut GuestCtx::new(&mut raw));
    set_s(&mut raw, layout::EMISSION_VREG, 1.0);
    s.hit(site("vfx.emissionScale"), &mut GuestCtx::new(&mut raw));
    assert_eq!(
        s.take_notes(),
        ["detail: vfx.limiterEmitLimit: 12 -> 8", "detail: ssao.enable: off", "detail: vfx.emissionScale: 1.0 -> 0.4"]
    );
    s.hit(limiter, &mut GuestCtx::new(&mut raw));
    assert!(s.take_notes().is_empty(), "said once a run");
    // (a hit that changes nothing says nothing, and leaves the first change to come)
    let dof = site("dof.cocQualityNear");
    s.set(Row::Dof, i64::from(DOF_HIGH));
    raw.x[layout::DOF_QUALITY_REG] = 2;
    s.hit(dof, &mut GuestCtx::new(&mut raw));
    assert!(s.take_notes().is_empty());
    raw.x[layout::DOF_QUALITY_REG] = 0;
    s.hit(dof, &mut GuestCtx::new(&mut raw));
    assert_eq!(s.take_notes(), ["detail: dof.cocQualityNear: 0 -> 2"]);
    // (the row's change: its sites say it again; another row's do not)
    s.set(Row::Particles, 0);
    raw.x[layout::LIMITER_REG] = 12;
    s.hit(limiter, &mut GuestCtx::new(&mut raw));
    raw.x[layout::SSAO_ENABLE_REG] = 1;
    s.hit(site("ssao.enable"), &mut GuestCtx::new(&mut raw));
    assert_eq!(s.take_notes(), ["detail: vfx.limiterEmitLimit: 12 -> 6"]);
}

#[test]
fn the_notes_are_kept_up_to_a_bound() {
    // (each row at its first choice changes 15 sites here (the fog has no renderer): three rounds of it, 45 lines,
    // before a frame takes them)
    let s = Shared::new();
    s.frame();
    s.frame();
    for _ in 0..3 {
        for row in Row::ALL {
            s.set(row, 0);
        }
        for i in 0..USES.len() {
            let mut raw = regs();
            raw.x[layout::FOG_REG] = 0;
            s.hit(i, &mut GuestCtx::new(&mut raw));
        }
    }
    assert_eq!(s.take_notes().len(), NOTES_KEPT);
    assert!(s.take_notes().is_empty());
}

fn s_reg(raw: &guest::Ctx, n: usize) -> f32 {
    f32::from_bits(raw.vreg[n][0] as u32)
}

fn set_s(raw: &mut guest::Ctx, n: usize, v: f32) {
    raw.vreg[n] = [u64::from(v.to_bits()), 0];
}

fn with(row: Row, choice: u8) -> Shared {
    let s = Shared::new();
    s.set(row, i64::from(choice));
    s
}

const FOG: u64 = 0x9100_0000;

fn fog_floats() -> [f32; 3] {
    layout::FOG_SCALE.map(|f| f.read(FOG).unwrap())
}

fn set_fog(v: [f32; 3]) {
    for (f, x) in layout::FOG_SCALE.into_iter().zip(v) {
        assert!(f.write(FOG, x));
    }
}

#[test]
fn its_rows_are_the_manifests() {
    let m = manifest();
    assert_eq!(m.settings.len(), KEYS.len());
    for (d, row) in m.settings.iter().zip(Row::ALL) {
        assert_eq!(d.key, row.key());
        let SettingKind::Choice { choices, .. } = &d.kind else { panic!("{}: a choice", d.key) };
        assert_eq!(choices.len(), usize::from(row.choices()), "{}", d.key);
        assert_eq!(choices[usize::from(row.game())], "Game's", "{}", d.key);
        assert_eq!(d.default, SettingValue::Int(i64::from(row.game())), "{}: Game's is the default", d.key);
        assert_eq!(d.store, Store::Options, "{}", d.key);
        assert!(!d.preset_exempt, "{}: the Quality preset sets it", d.key);
        assert_eq!(d.legacy_id, None, "{}: a new setting takes no legacy id", d.key);
        assert_eq!(Row::of_key(&d.key), Some(row));
    }
    assert_eq!(Row::of_key("shadow_resolution"), None);
}

#[test]
fn its_sites_are_its_manifests_and_take_handlers() {
    let sites: Vec<&str> = USES.iter().map(|u| u.site).collect();
    assert_eq!(manifest().sites.as_ref(), sites.as_slice());
    for site in sites {
        let id = SiteId::by_name(site).expect("in the site tables");
        assert!(!id.is_outcome(), "{site}: a mod may handle it");
        assert_eq!(id.owner(), ID, "{site}: the mod's own");
    }
}

#[test]
fn a_choice_that_is_no_rows_is_games() {
    let s = Shared::new();
    for row in Row::ALL {
        assert_eq!(s.choice(row), row.game());
        s.set(row, 0);
        assert_eq!(s.choice(row), 0);
        s.set(row, i64::from(row.choices()));
        assert_eq!(s.choice(row), row.game(), "{row:?}: past the last");
        s.set(row, -1);
        assert_eq!(s.choice(row), row.game());
    }
}

#[test]
fn games_leaves_every_register_and_the_fog_alone_and_hooks_nothing() {
    fake::reset();
    fake::map(FOG, 0x1200);
    set_fog([1.0, 1.0, 1.0]);
    let s = Shared::new();
    for _ in 0..3 {
        s.frame();
    }
    let mut raw = regs();
    raw.x[layout::FOG_REG] = FOG;
    let (x, v) = (raw.x, raw.vreg);
    run_all(&s, &mut raw);
    assert_eq!(raw.x, x);
    assert_eq!(raw.vreg, v);
    assert_eq!(fog_floats(), [1.0, 1.0, 1.0]);
    assert!(s.take_notes().is_empty(), "nothing changed, nothing said");
    for u in USES {
        assert!(!(u.wants)(u.row.game()), "{}: on at Game's", u.site);
    }
}

#[test]
fn each_choice_wants_only_the_sites_it_changes() {
    // (a row's choice other than Game's hooks at least one of its sites, and none of another row's)
    for row in Row::ALL {
        for c in (0..row.choices()).filter(|&c| c != row.game()) {
            let mine: Vec<&str> = USES.iter().filter(|u| u.row == row && (u.wants)(c)).map(|u| u.site).collect();
            assert!(!mine.is_empty(), "{row:?} {c}: no site");
        }
    }
    assert!(!(USES[4].wants)(AO_LOW), "ssao.enable: Off alone");
    assert!(!(USES[5].wants)(AO_OFF), "ssao.saoSamples: not on Off");
    assert!(!(USES[8].wants)(2), "bloom.exIteration: Low alone");
    assert!(!(USES[10].wants)(DOF_OFF), "dof.cocQualityNear: not on Off");
    assert!(!(USES[14].wants)(1), "reflection.planarBlurNum: Low alone");
}

#[test]
fn level_of_detail_scales_the_coefficient() {
    for (c, f) in LOD_FACTORS.into_iter().enumerate() {
        let s = with(Row::Lod, c as u8);
        let mut raw = regs();
        set_s(&mut raw, layout::LOD_COEF_VREG, 0.8);
        one(&s, &mut raw, Shared::lod_coef);
        assert_eq!(s_reg(&raw, layout::LOD_COEF_VREG), 0.8 * f, "choice {c}");
    }
    assert_eq!(LOD_FACTORS[usize::from(Row::Lod.game())], 1.0);
}

#[test]
fn tree_and_bush_distance_scales_the_six_and_the_undergrowth() {
    for (c, f) in FOLIAGE_FACTORS.into_iter().enumerate() {
        let s = with(Row::Foliage, c as u8);
        let mut raw = regs();
        let before = raw.vreg;
        one(&s, &mut raw, Shared::foliage_distances);
        for r in layout::FOLIAGE_VREGS {
            assert_eq!(s_reg(&raw, r), f32::from_bits(before[r][0] as u32) * f, "choice {c}, s{r}");
        }
        assert_eq!(raw.vreg[10], before[10], "s10 is no distance");
        let mut raw = regs();
        one(&s, &mut raw, Shared::undergrowth_distances);
        for r in layout::UNDERGROWTH_VREGS {
            assert_eq!(s_reg(&raw, r), f32::from_bits(before[r][0] as u32) * f, "choice {c}, s{r}");
        }
        assert_eq!(raw.vreg[9], before[9]);
    }
    assert_eq!(undergrowth_factor(0.1), UNDERGROWTH_MIN_FACTOR, "the undergrowth's factor 0.25 or more");
    assert_eq!(undergrowth_factor(0.6), 0.6);
}

#[test]
fn ambient_occlusions_samples_stay_1_to_16() {
    assert_eq!(sao_samples(AO_OFF, 8), None, "Off: the samples as the game's");
    assert_eq!(sao_samples(3, 8), None, "Game's");
    assert_eq!(sao_samples(AO_LOW, 8), Some(4));
    assert_eq!(sao_samples(AO_LOW, 3), Some(2), "at least 2");
    assert_eq!(sao_samples(AO_LOW, 1), Some(1), "never above the game's");
    assert_eq!(sao_samples(AO_MEDIUM, 10), Some(8));
    assert_eq!(sao_samples(AO_MEDIUM, 2), Some(2));
    assert_eq!(sao_samples(AO_HIGH, 6), Some(9));
    assert_eq!(sao_samples(AO_HIGH, 12), Some(16), "at most 16");
    assert_eq!(sao_samples(AO_HIGHEST, 4), Some(16));
    for c in [AO_LOW, AO_MEDIUM, AO_HIGH, AO_HIGHEST] {
        for game in [0, 1, 7, 16, 17, 40, u32::MAX] {
            let n = sao_samples(c, game).unwrap();
            assert!((1..=16).contains(&n), "choice {c}, game's {game}: {n}");
        }
    }
    let s = with(Row::Ao, AO_HIGH);
    let mut raw = regs();
    raw.x[layout::SAO_SAMPLES_REG] = 6;
    one(&s, &mut raw, Shared::sao_samples);
    assert_eq!(raw.x[layout::SAO_SAMPLES_REG], 9);
}

#[test]
fn ambient_occlusion_off_from_the_second_frame() {
    let s = with(Row::Ao, AO_OFF);
    let mut raw = regs();
    raw.x[layout::SSAO_ENABLE_REG] = 1;
    one(&s, &mut raw, Shared::ssao_enable);
    assert_eq!(raw.x[layout::SSAO_ENABLE_REG], 1, "not on the first frame");
    s.frame();
    one(&s, &mut raw, Shared::ssao_enable);
    assert_eq!(raw.x[layout::SSAO_ENABLE_REG], 1, "nor the second's start");
    s.frame();
    one(&s, &mut raw, Shared::ssao_enable);
    assert_eq!(raw.x[layout::SSAO_ENABLE_REG], 0, "off from then on");
    let low = with(Row::Ao, AO_LOW);
    low.frame();
    low.frame();
    raw.x[layout::SSAO_ENABLE_REG] = 1;
    one(&low, &mut raw, Shared::ssao_enable);
    assert_eq!(raw.x[layout::SSAO_ENABLE_REG], 1, "Low keeps it on");
}

#[test]
fn bloom_off_low_and_medium() {
    let mut raw = regs();
    raw.x[layout::BLOOM_ENABLE_REG] = 1;
    one(&with(Row::Bloom, BLOOM_OFF), &mut raw, Shared::bloom_enable);
    assert_eq!(raw.x[layout::BLOOM_ENABLE_REG], 0);
    for (c, f, ex) in [(BLOOM_LOW, 0.5, 0), (2, 0.75, 3)] {
        let s = with(Row::Bloom, c);
        let mut raw = regs();
        raw.x[layout::BLOOM_ENABLE_REG] = 1;
        raw.x[layout::BLOOM_EX_REG] = 3;
        set_s(&mut raw, layout::BLOOM_SCALE_VREG, 0.25);
        one(&s, &mut raw, Shared::bloom_enable);
        one(&s, &mut raw, Shared::bloom_scale);
        one(&s, &mut raw, Shared::bloom_ex);
        assert_eq!(raw.x[layout::BLOOM_ENABLE_REG], 1, "choice {c}: on");
        assert_eq!(s_reg(&raw, layout::BLOOM_SCALE_VREG), 0.25 * f, "choice {c}");
        assert_eq!(raw.x[layout::BLOOM_EX_REG], ex, "choice {c}");
    }
    let mut raw = regs();
    raw.x[layout::BLOOM_EX_REG] = u64::from((-2i32).cast_unsigned());
    one(&with(Row::Bloom, BLOOM_LOW), &mut raw, Shared::bloom_ex);
    assert_eq!(raw.x[layout::BLOOM_EX_REG], u64::from((-2i32).cast_unsigned()), "never raised");
    let mut raw = regs();
    let before = raw.vreg;
    one(&with(Row::Bloom, BLOOM_OFF), &mut raw, Shared::bloom_scale);
    assert_eq!(raw.vreg, before, "Off: no draw to size");
}

#[test]
fn depth_of_field_quality_stays_0_to_2() {
    let mut raw = regs();
    raw.x[layout::DOF_ENABLE_REG] = 1;
    one(&with(Row::Dof, DOF_OFF), &mut raw, Shared::dof_enable);
    assert_eq!(raw.x[layout::DOF_ENABLE_REG], 0);
    for (c, q) in [(DOF_LOW, 0), (DOF_HIGH, 2)] {
        for game in [0u64, 1, 2, 3, 7] {
            let s = with(Row::Dof, c);
            let mut raw = regs();
            raw.x[layout::DOF_QUALITY_REG] = game;
            one(&s, &mut raw, Shared::dof_quality);
            assert_eq!(raw.x[layout::DOF_QUALITY_REG], q, "choice {c}, game's {game}");
            raw.x[layout::DOF_ENABLE_REG] = 1;
            one(&s, &mut raw, Shared::dof_enable);
            assert_eq!(raw.x[layout::DOF_ENABLE_REG], 1, "choice {c}: on");
        }
    }
    let mut raw = regs();
    raw.x[layout::DOF_QUALITY_REG] = 3;
    one(&Shared::new(), &mut raw, Shared::dof_quality);
    assert_eq!(raw.x[layout::DOF_QUALITY_REG], 3, "Game's: the game's own");
}

#[test]
fn water_reflections_shrink_and_low_drops_the_blur_at_both_reads() {
    for (c, f, blur) in [(REFLECTIONS_LOW, 0.5, 0), (1, 0.75, 4)] {
        let s = with(Row::Reflections, c);
        let mut raw = regs();
        set_s(&mut raw, layout::REFLECTION_X_VREG, 1.0);
        set_s(&mut raw, layout::REFLECTION_Y_VREG, 0.5);
        one(&s, &mut raw, Shared::reflection_x);
        one(&s, &mut raw, Shared::reflection_y);
        assert_eq!(s_reg(&raw, layout::REFLECTION_X_VREG), f, "choice {c}");
        assert_eq!(s_reg(&raw, layout::REFLECTION_Y_VREG), 0.5 * f, "choice {c}");
        for _ in 0..2 {
            raw.x[layout::REFLECTION_BLUR_REG] = 4;
            one(&s, &mut raw, Shared::reflection_blur);
            assert_eq!(raw.x[layout::REFLECTION_BLUR_REG], blur, "choice {c}: both reads the same");
        }
    }
}

#[test]
fn volumetric_fog_never_above_the_games() {
    fake::reset();
    fake::map(FOG, 0x1200);
    let mut raw = regs();
    raw.x[layout::FOG_REG] = FOG;
    for (c, want) in [(0, [0.5, 0.5, 0.4]), (1, [0.75, 0.6, 0.4]), (2, [1.0, 0.6, 0.4])] {
        set_fog([1.0, 0.6, 0.4]);
        one(&with(Row::Fog, c), &mut raw, Shared::fog_scale);
        assert_eq!(fog_floats(), want, "choice {c}");
    }
    raw.x[layout::FOG_REG] = 0;
    one(&with(Row::Fog, 0), &mut raw, Shared::fog_scale);
    raw.x[layout::FOG_REG] = 0x9900_0000;
    one(&with(Row::Fog, 0), &mut raw, Shared::fog_scale);
}

#[test]
fn reflection_updates_keep_the_cap_and_budget_rules() {
    // (Every 4th, 3rd, 2nd frame: no face between; on its frames the burst cut to 2, 3, or kept)
    for (c, (stride, burst)) in PROBE_STRIDES.into_iter().enumerate() {
        for frame in 0..12 {
            let on = frame % stride == 0;
            assert_eq!(probe_faces(c as u8, frame, 1, 32), (u32::from(on), 32), "choice {c}, frame {frame}");
            let (cap, budget) = probe_faces(c as u8, frame, 7, 32);
            assert_eq!(cap, if on { burst.min(7) } else { 0 }, "choice {c}, frame {frame}: the burst");
            assert_eq!(budget, if on && burst < 7 { 6 } else { 32 }, "choice {c}, frame {frame}: the budget");
        }
    }
    assert_eq!(probe_faces(0, 4, 7, 32), (2, 6), "Every 4th frame: the burst at most 2");
    assert_eq!(probe_faces(1, 3, 7, 32), (3, 6), "Every 3rd frame: at most 3");
    assert_eq!(probe_faces(2, 2, 7, 32), (7, 32), "Every 2nd frame: the game's burst");
    assert_eq!(probe_faces(Row::Probes.game(), 1, 1, 32), (1, 32), "Game's");
    assert_eq!(probe_faces(Row::Probes.game(), 1, 7, 32), (7, 32));
    // (2 and 3 faces a frame: where the game asks 1 alone; the budget lowered to 6, never raised)
    assert_eq!(probe_faces(4, 1, 1, 32), (2, 6));
    assert_eq!(probe_faces(5, 1, 1, 32), (3, 6));
    assert_eq!(probe_faces(5, 1, 1, 4), (3, 4), "never raised");
    assert_eq!(probe_faces(4, 1, 7, 32), (7, 32), "the burst left alone");
    assert_eq!(probe_faces(5, 1, 0, 32), (0, 32), "no face asked, none given");
    for c in 0..Row::Probes.choices() {
        for frame in 0..24 {
            for cap in 0..=7 {
                for budget in [0, 1, 5, 6, 7, 32] {
                    let (n, b) = probe_faces(c, frame, cap, budget);
                    assert!(n <= 7, "choice {c}: cap {n}");
                    assert!(b <= budget, "choice {c}: budget raised");
                    if n > 1 && n != cap {
                        assert!(b <= 6, "choice {c}: {n} faces with a budget of {b}");
                    }
                }
            }
        }
    }
}

#[test]
fn reflection_updates_follow_the_mods_frames() {
    let s = with(Row::Probes, 0);
    let mut raw = regs();
    let mut caps = Vec::new();
    for _ in 0..8 {
        raw.x[layout::PROBE_CAP_REG] = 1;
        raw.x[layout::PROBE_BUDGET_REG] = 32;
        s.hit(site("cubemap.faceBudget"), &mut GuestCtx::new(&mut raw));
        caps.push(raw.x[layout::PROBE_CAP_REG]);
        assert_eq!(raw.x[layout::PROBE_BUDGET_REG], 32);
        s.frame();
    }
    assert_eq!(caps, [1, 0, 0, 0, 1, 0, 0, 0], "a face every 4th frame");
    assert_eq!(s.take_notes(), ["detail: cubemap.faceBudget: 1 -> 0"]);
    let ultra = with(Row::Probes, 5);
    raw.x[layout::PROBE_CAP_REG] = 1;
    raw.x[layout::PROBE_BUDGET_REG] = 32;
    ultra.hit(site("cubemap.faceBudget"), &mut GuestCtx::new(&mut raw));
    assert_eq!((raw.x[layout::PROBE_CAP_REG], raw.x[layout::PROBE_BUDGET_REG]), (3, 6));
    let game = Shared::new();
    raw.x[layout::PROBE_CAP_REG] = 7;
    one(&game, &mut raw, Shared::probe_faces);
    assert_eq!((raw.x[layout::PROBE_CAP_REG], raw.x[layout::PROBE_BUDGET_REG]), (7, 6), "Game's: no write");
}

#[test]
fn particles_scale_both_emissions_and_lower_the_limiter() {
    for (c, (f, lf)) in EMISSION_FACTORS.into_iter().zip(LIMITER_FACTORS).enumerate() {
        let s = with(Row::Particles, c as u8);
        let mut raw = regs();
        set_s(&mut raw, layout::EMISSION_VREG, 2.0);
        set_s(&mut raw, layout::DISTANCE_EMISSION_VREG, 3.0);
        raw.x[layout::LIMITER_REG] = 10;
        one(&s, &mut raw, Shared::emission);
        one(&s, &mut raw, Shared::distance_emission);
        one(&s, &mut raw, Shared::limiter);
        assert_eq!(s_reg(&raw, layout::EMISSION_VREG), 2.0 * f, "choice {c}");
        assert_eq!(s_reg(&raw, layout::DISTANCE_EMISSION_VREG), 3.0 * f, "choice {c}");
        assert_eq!(raw.x[layout::LIMITER_REG], u64::from(limited(10, lf)), "choice {c}");
    }
    assert_eq!(limited(10, 0.5), 5);
    assert_eq!(limited(3, 0.6), 2, "rounded up");
    assert_eq!(limited(5, 0.75), 4);
    assert_eq!(limited(1, 0.5), 1, "at least 1");
    assert_eq!(limited(0, 0.5), 0, "never raised");
    for n in [1, 2, 7, 64, u32::MAX] {
        for f in LIMITER_FACTORS {
            assert!((1..=n).contains(&limited(n, f)), "{n} x {f}");
        }
    }
}

#[test]
fn it_does_not_start_without_its_permission() {
    fake::reset();
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::new(MemDisk::new()));
    let id = ModId::new(ID);
    let mut cx = services.cx(&main, &id, Grants::default());
    let mut m = Detail::new();
    assert!(matches!(m.start(&mut cx), Err(ModError::Api(_))));
}
