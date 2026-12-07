//! Ported compute recording lifecycle (`life`: `begin`, `end`, `endDeferred`, `submitDeferred`) and list-gated
//! compute helpers (`helpers`, `helpers2`, `f169`, `f117`, `f203`, `f110`, `f86`, `f31`, `f6`).

pub mod f110;
pub mod f117;
pub mod f169;
pub mod f203;
pub mod f31;
pub mod f6;
pub mod f86;
pub mod helpers;
pub mod helpers2;
pub mod life;

#[cfg(test)]
mod tests;

use game_sites::SiteFn;

const BASE_SITES: &[(&str, SiteFn)] = &[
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
    ("compute.ssboBindFast", helpers::on_ssbo_bind_fast),
    ("compute.bindTexture.j0", helpers::call::bind_texture),
    ("compute.bindTexture.j1", helpers::call::bind_texture),
    ("compute.bindTexture.j2", helpers::call::bind_texture),
    ("compute.bindTexture.j3", helpers::call::bind_texture),
    ("compute.bindTexture.j4", helpers::call::bind_texture),
    ("compute.bindTexture.j5", helpers::call::bind_texture),
    ("compute.bindTexture.j6", helpers::call::bind_texture),
    ("compute.bindTexture.j7", helpers::call::bind_texture),
    ("compute.bindTexture.j8", helpers::call::bind_texture),
    ("compute.bindTexture.j9", helpers::call::bind_texture),
    ("compute.bindImg0662e0.j0", helpers::call::bind_image),
    ("compute.bindImg0662e0.j1", helpers::call::bind_image),
    ("compute.bindImg0662e0.j2", helpers::call::bind_image),
    ("compute.bindImg0662e0.j3", helpers::call::bind_image),
    ("compute.bindImg0662e0.j4", helpers::call::bind_image),
    ("compute.bindImg0662e0.j5", helpers::call::bind_image),
    ("compute.bindImg0662e0.j6", helpers::call::bind_image),
    ("compute.bindImg0662e0.j7", helpers::call::bind_image),
    ("compute.bindImg0662e0.j8", helpers::call::bind_image),
    ("compute.bindImg0662e0.j9", helpers::call::bind_image),
    ("compute.bindImg0662e0.j10", helpers::call::bind_image),
    ("compute.bindImg0662e0.j11", helpers::call::bind_image),
    ("compute.programBind.j0", helpers::call::bind_program),
    ("compute.programBind.j1", helpers::call::bind_uniform_buffer),
    ("compute.programBind.j2", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j0", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j1", helpers::call::bind_storage_buffer),
    ("compute.binds19.j2", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j3", helpers::call::bind_storage_buffer),
    ("compute.binds19.j4", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j5", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j6", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j7", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j8", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j9", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j10", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j11", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j12", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j13", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j14", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j15", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j16", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j17", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j18", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j19", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j20", helpers::call::bind_uniform_buffer),
    ("compute.binds19.j21", helpers::call::bind_uniform_buffer),
    ("compute.bindUbo583170.j0", helpers::call::bind_uniform_buffer),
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
    ("compute.f31.signal0", helpers::call::event_signal),
    ("compute.f31.signal1", helpers::call::event_signal),
    ("compute.f31.signal2", helpers::call::event_signal),
    ("compute.f31.dispatch0", helpers::call::dispatch_compute),
    ("compute.f31.barrier0", helpers::call::barrier),
    ("compute.f31.indirect0", helpers::call::dispatch_compute_indirect),
    ("compute.f31.barrier1", helpers::call::barrier),
    ("compute.f31.barrier2", helpers::call::barrier),
    ("compute.f31.indirect1", helpers::call::dispatch_compute_indirect),
    ("compute.f31.barrier3", helpers::call::barrier),
    ("compute.f31.barrier4", helpers::call::barrier),
    ("compute.f31.barrier5", helpers::call::barrier),
    ("compute.f31.barrier6", helpers::call::barrier),
    ("compute.f31.barrier7", helpers::call::barrier),
    ("compute.f31.indirect2", helpers::call::dispatch_compute_indirect),
    ("compute.f31.bindNamedBlock", f31::on_bind_named_block),
    ("compute.f31.bindNamedBlockListed", f31::on_bind_named_block_listed),
    ("compute.barrierHelper34bc040", f203::on_h3),
];

const TOTAL_SITES: usize = BASE_SITES.len() + f6::SITES.len();

const SITES_ARR: [(&str, SiteFn); TOTAL_SITES] = {
    let mut out = [("", helpers::on_program_bind as SiteFn); TOTAL_SITES];
    let mut i = 0;
    while i < BASE_SITES.len() {
        out[i] = BASE_SITES[i];
        i += 1;
    }
    let mut j = 0;
    while j < f6::SITES.len() {
        out[i + j] = f6::SITES[j];
        j += 1;
    }
    out
};

/// Compute lifecycle, helper, and caller hook sites (exported for Task 9 wiring into `crate::SITES`).
pub const SITES: &[(&str, SiteFn)] = &SITES_ARR;
