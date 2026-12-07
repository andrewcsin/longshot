//! Ported compute recording lifecycle (`life`: `begin`, `end`, `endDeferred`, `submitDeferred`) and list-gated
//! compute helpers (`helpers`).

pub mod f6;
pub mod helpers;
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
    ("compute.bindBlock", helpers::on_bind_block),
    ("compute.bindBlockListed", helpers::on_bind_block_listed),
    ("compute.bindBlockShader", helpers::on_bind_block_shader),
    ("compute.bindTexture", helpers::on_bind_texture),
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

/// Compute lifecycle, helper, and F6 region/pass hook sites (exported for Task 9 wiring into `crate::SITES`).
pub const SITES: &[(&str, SiteFn)] = &SITES_ARR;
