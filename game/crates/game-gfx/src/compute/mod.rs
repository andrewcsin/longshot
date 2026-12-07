//! Ported compute recording lifecycle (`life`: `begin`, `end`, `endDeferred`, `submitDeferred`) and list-gated
//! compute helpers (`helpers`, `helpers2`, `f169`, `f117`, `f203`, `f110`, `f86`).

pub mod f110;
pub mod f117;
pub mod f169;
pub mod f203;
pub mod f86;
pub mod helpers;
pub mod helpers2;
pub mod life;

#[cfg(test)]
mod tests;

use game_sites::SiteFn;

/// Compute lifecycle and helper hook sites (exported for Task 9 wiring into `crate::SITES`).
pub const SITES: &[(&str, SiteFn)] = &[
    ("compute.begin", life::on_begin),
    ("compute.end", life::on_end),
    ("compute.endDeferred", life::on_end_deferred),
    ("compute.submitDeferred", life::on_submit_deferred),
    ("compute.programBind", helpers::on_program_bind),
    ("compute.binds19", helpers::on_binds19),
    ("compute.eventSignal", helpers::on_event_signal),
    ("compute.eventWait", helpers::on_event_wait),
    ("compute.barrierHelper", helpers::on_barrier_helper),
    ("compute.uboBindFast", helpers::on_ubo_bind_fast),
    ("compute.bindBlock", helpers::on_bind_block),
    ("compute.bindBlockListed", helpers::on_bind_block_listed),
    ("compute.bindBlockShader", helpers::on_bind_block_shader),
    ("compute.bindTexture", helpers::on_bind_texture),
    ("compute.nngfxDispatch", helpers2::on_nngfx_dispatch),
    ("compute.nngfxBindProgram", helpers2::on_nngfx_bind_program),
    ("compute.nngfxBindUbo", helpers2::on_nngfx_bind_ubo),
    ("compute.nngfxBindSsbo", helpers2::on_nngfx_bind_ssbo),
    ("compute.nngfxBindTexture", helpers2::on_nngfx_bind_texture),
    ("compute.bindUbo583170", helpers2::on_bind_ubo_583170),
    ("compute.bindUbo29f590", helpers2::on_bind_ubo_29f590),
    ("compute.bindTex298a70", helpers2::on_bind_tex_298a70),
    ("compute.bindImg0662e0", helpers2::on_bind_img_0662e0),
    ("compute.bindSsbo100210", helpers2::on_bind_ssbo_100210),
    ("compute.bindUbo101060", helpers2::on_bind_ubo_101060),
    ("compute.bindSsbo1060f0", helpers2::on_bind_ssbo_1060f0),
    ("compute.bindTexDefStage0", helpers::call::bind_textures_deferred),
    ("compute.bindTexDefStage1", helpers::call::bind_textures_deferred),
    ("compute.bindTexDefStages", helpers::call::bind_textures_deferred),
    ("compute.f169.s0", f169::on_s0),
    ("compute.f169.s1", f169::on_s1),
    ("compute.f169.s2", f169::on_s2),
    ("compute.f169.s3", f169::on_s3),
    ("compute.f117.s0", f117::on_s0),
    ("compute.f117.s1", f117::on_s1),
    ("compute.f117.s2", f117::on_s2),
    ("compute.f203.s0", f203::on_s0),
    ("compute.f203.s1", f203::on_s1),
    ("compute.f203.s2", f203::on_s2),
    ("compute.f203.h0", f203::on_h0),
    ("compute.f203.h1", f203::on_h1),
    ("compute.f203.h2", f203::on_h2),
    ("compute.f203.h3", f203::on_h3),
    ("compute.f110.s0", f110::on_s0),
    ("compute.f110.s1", f110::on_s1),
    ("compute.f110.s2", f110::on_s2),
    ("compute.f110.s3", f110::on_s3),
    ("compute.f110.s4", f110::on_s4),
    ("compute.f110.s5", f110::on_s5),
    ("compute.f86.s0", f86::on_s0),
    ("compute.f86.s1", f86::on_s1),
    ("compute.f86.s2", f86::on_s2),
];
