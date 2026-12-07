//! Ported compute recording lifecycle (`life`: `begin`, `end`, `endDeferred`, `submitDeferred`) and list-gated
//! compute helpers (`helpers`).

pub mod f117;
pub mod f169;
pub mod helpers;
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
    ("compute.f169.s0", f169::on_s0),
    ("compute.f169.s1", f169::on_s1),
    ("compute.f169.s2", f169::on_s2),
    ("compute.f169.s3", f169::on_s3),
    ("compute.f117.s0", f117::on_s0),
    ("compute.f117.s1", f117::on_s1),
    ("compute.f117.s2", f117::on_s2),
];
