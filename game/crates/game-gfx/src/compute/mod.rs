//! Ported compute recording lifecycle (`life`: `begin`, `end`, `endDeferred`, `submitDeferred`) and list-gated
//! compute helpers (`helpers`, `helpers2`, `f169`, `f117`, `f203`, `f110`, `f86`).

pub mod f110;
pub mod f117;
pub mod f169;
pub mod f203;
pub mod f31;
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
];
