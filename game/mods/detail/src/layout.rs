//! The registers and fields of the build e0f3ccfa (the game's 1.1.1) this mod reads and writes at its sites
//! (`sites.toml`), by name.

use game_core::mem::Field;

/// The model LOD start coefficient (s0), at `lod.modelStartCoefDocked` and `lod.modelStartCoefHandheld`.
pub const LOD_COEF_VREG: usize = 0;

/// The foliage view's tree distances at `foliage.lodDistances`: ornament (s8), shoot leaf (s9), low tree (s11), tree
/// shadow (s12), the LOD 0-1 (s13) and 1-2 (s0) ranges.
pub const FOLIAGE_VREGS: [usize; 6] = [8, 9, 11, 12, 13, 0];
/// The undergrowth's near (s8) and far (s0) distances at `foliage.undergrowthDistances`.
pub const UNDERGROWTH_VREGS: [usize; 2] = [8, 0];

/// The SSAO object's is_enable byte (w9), at `ssao.enable`.
pub const SSAO_ENABLE_REG: usize = 9;
/// The SAO sample count (w8), at `ssao.saoSamples`.
pub const SAO_SAMPLES_REG: usize = 8;
/// The SAO path's sample counts that have a spiral-turn constant (the game's table).
pub const SAO_SAMPLES: core::ops::RangeInclusive<u32> = 1..=16;

/// The bloom object's enable byte (w8), at `bloom.enable`.
pub const BLOOM_ENABLE_REG: usize = 8;
/// The bloom's resolution scale (s10), at `bloom.resolutionScale`.
pub const BLOOM_SCALE_VREG: usize = 10;
/// The bloom's extra-blur pass count (w21), at `bloom.exIteration`.
pub const BLOOM_EX_REG: usize = 21;

/// The depth of field object's enable byte (w8), at `dof.enable`.
pub const DOF_ENABLE_REG: usize = 8;
/// The lens DoF's quality (w8), at `dof.cocQualityNear` and `dof.cocQualityFar`.
pub const DOF_QUALITY_REG: usize = 8;
/// The highest quality the tap tables hold (3 reads the lens's own counts, which nothing was found to write).
pub const DOF_QUALITY_MAX: u32 = 2;

/// The planar reflection's width scale (s2), at `reflection.planarScaleX`.
pub const REFLECTION_X_VREG: usize = 2;
/// Its height scale (s1), at `reflection.planarScaleY`.
pub const REFLECTION_Y_VREG: usize = 1;
/// Its blur pass count (w8), at `reflection.planarBlurNum` and `reflection.planarBlurNumLoop`.
pub const REFLECTION_BLUR_REG: usize = 8;

/// The cube map scheduler's faces-per-unit cap (w9), at `cubemap.faceBudget`: 1 one face a frame, 7 the whole cube.
pub const PROBE_CAP_REG: usize = 9;
/// The frame's face budget across units (w10), at `cubemap.faceBudget`.
pub const PROBE_BUDGET_REG: usize = 10;
/// The most faces a frame may hold where the cap is raised past 1 (the face slots it indexes: 6).
pub const PROBE_BUDGET_MAX: u32 = 6;

/// The volume fog renderer (x19), at `volumeFog.resScale`.
pub const FOG_REG: usize = 19;
/// This frame's resolution scale, three floats (the Console or Handheld one the renderer picked).
pub const FOG_SCALE: [Field<f32>; 3] = [Field::new(0x1168), Field::new(0x116c), Field::new(0x1170)];

/// A time-based emitter's emission rate scale (s9), at `vfx.emissionScale`.
pub const EMISSION_VREG: usize = 9;
/// A distance-based emitter's emissions this frame (s1), at `vfx.distanceEmissionScale`.
pub const DISTANCE_EMISSION_VREG: usize = 1;
/// An effect limiter group's emit limit (w9), at `vfx.limiterEmitLimit`.
pub const LIMITER_REG: usize = 9;
